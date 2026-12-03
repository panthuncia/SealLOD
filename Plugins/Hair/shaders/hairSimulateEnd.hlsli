// The simulate pass's frame of one guide after its substeps (hairSimulate.hlsl): included as text in the body of HairSimulate and
// of the team kernel's HairTeamEnd (step S12d, hairSimulateTeam.hlsli). Expects the names hairSimulateBegin.hlsli declares and the
// substep loop's counters.
    // Step S9: the far tier's fast solver carries the frames onto where its segments now are (no twist), so the passes
    // that read them see live frames in every tier.
    if (!framed && keepsFrames && substepCount != 0u && pointCount >= 3u)
    {
        HairRodCarryFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, rootRotation, follow.basis[2]);
    }
    // Step S4f: a guide whose state is no longer finite (a solve that failed) starts again from its rest pose, at rest, and
    // is counted (HAIR_SIM_METRIC_NONFINITE_RESETS): one guide's failure no longer spreads into the frame's metrics.
    uint nonfiniteResets = 0u;
    if (framed && substepCount != 0u)
    {
        bool finite = true;
        for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
        {
            const float3 position = guidePoints[base + pointIndex].position;
            finite = finite && all(position == position) && all(abs(position) < 1.0e30f);
        }
        if (!finite)
        {
            for (pointIndex = 0u; pointIndex < pointCount; ++pointIndex)
            {
                HairGuidePoint state = guidePoints[base + pointIndex];
                state.position = state.rigid;
                state.solverPrevious = state.rigid;
                state.solverSeconds = 0.0f;
                guidePoints[base + pointIndex] = state;
            }
            HairRodResetFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, rootRotation, follow.basis[2], 0u);
            HairRodResetFrames(guidePoints, guideFrames, guideRest, restBase, base, pointCount, rootRotation, follow.basis[2], 1u);
            nonfiniteResets = 1u;
            slide = 0.0f;
        }
    }
    if (tracing)
    {
        // The header: how far the trace has got, and full when the buffer is.
        simTrace[3] = pointCount;
        simTrace[4] = traceCursor;
        simTrace[6] = sim.frameNumber;
        if (traceCursor >= traceCapacity)
        {
            simTrace[0] = HAIR_SIM_TRACE_STATE_FULL;
        }
    }

    uint frameVelocityGuides = 0u;
    // Step S12a (hair.sim rod_frame_velocity, HAIR_SIM_TEST_FRAME_VELOCITY): a guide nearly still over the frame (its points' largest
    // move under HAIR_ROD_FRAME_VELOCITY_CAP sleep speeds) whose last substep is much faster (HAIR_ROD_FRAME_VELOCITY_RATIO times, and
    // above the sleep speed) is in a substep-scale cycle (a contact admitted and let go of in turn, the solve overshooting a strongly
    // bent root against a prop: 0.03-0.4 m/s at the substep, 0-5 mm/s between the frames' ends, which is all that is drawn). Its
    // velocity becomes its motion over the frame: a low-pass on the velocity of a guide at rest, which takes the cycle's energy out
    // every frame so that it can count quiet steps (and its neighbours through the grid) and sleep. Smooth motion is not touched: its
    // last substep's speed is its speed over the frame.
    // Step S17d: the fast solver's too (its contacts by projection, length pass and clamp can leave a resting guide a substep cycle).
    if ((rod || fast) && advance && substepCount != 0u && (sim.testFlags & HAIR_SIM_TEST_FRAME_VELOCITY) != 0u && sim.sleepSpeed > 0.0f && pointCount >= 3u)
    {
        const float frameSeconds = sim.stepSeconds * (float)sim.stepCount;
        float frameMoved = 0.0f;
        float lastSpeed = 0.0f;
        for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
        {
            const HairGuidePoint state = guidePoints[base + pointIndex];
            frameMoved = max(frameMoved, distance(state.position, state.previousPosition));
            lastSpeed = state.solverSeconds > 0.0f ? max(lastSpeed, distance(state.position, state.solverPrevious) / state.solverSeconds) : lastSpeed;
        }
        const float frameSpeed = frameMoved / frameSeconds;
        if (frameSpeed < HAIR_ROD_FRAME_VELOCITY_CAP * sim.sleepSpeed && lastSpeed >= max(sim.sleepSpeed, HAIR_ROD_FRAME_VELOCITY_RATIO * frameSpeed))
        {
            for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
            {
                const HairGuidePoint state = guidePoints[base + pointIndex];
                guidePoints[base + pointIndex].solverPrevious = state.position - (state.position - state.previousPosition) * (state.solverSeconds / frameSeconds);
            }
            ++frameVelocityGuides;
        }
    }

    // What a substep of no length moved keeps its velocity.
    for (pointIndex = 2u; pointIndex < pointCount && substepCount != 0u && !advance; ++pointIndex)
    {
        const HairGuidePoint state = guidePoints[base + pointIndex];
        guidePoints[base + pointIndex].solverPrevious = state.solverPrevious + (state.position - state.previousPosition - rootMove);
    }

    // What the frame left, for the CPU: stretch, speed, distance from the rigid pose and clearance of the simulated
    // points (2 and up), and how far the frame moved them relative to the root.
    float stretchMax = 0.0f;
    float stretchSum = 0.0f;
    float speedMax = 0.0f;
    float speedSum = 0.0f;
    float deviationSum = 0.0f;
    float clearance = 1.0e6f;
    float motion = 0.0f;
    float compressionMax = 0.0f;
    // The guide's segments by strain, HAIR_SIM_METRIC_STRAIN_BINS bins of 8-bit counts four to a uint (a guide has at most
    // 65 points), added to the instance's histogram once per guide.
    uint strainBins[HAIR_SIM_METRIC_STRAIN_BINS / 4u];
    uint binIndex;
    for (binIndex = 0u; binIndex < HAIR_SIM_METRIC_STRAIN_BINS / 4u; ++binIndex)
    {
        strainBins[binIndex] = 0u;
    }
    const HairGuidePoint rootPoint = guidePoints[base];
    const float3 rootMotion = rootPoint.position - rootPoint.previousPosition;
    uint contactPoints = 0u; // points the last substep's contacts pushed on (a normal reaction), for the guide view
    HairGuidePoint lowerPoint = guidePoints[base + min(1u, pointCount - 1u)];
    for (pointIndex = 2u; pointIndex < pointCount; ++pointIndex)
    {
        const HairGuidePoint state = guidePoints[base + pointIndex];
        const float restLength = distance(state.rigid, lowerPoint.rigid);
        // Step S7: a segment between pins is not measured (a sliding tie stretches it).
        const bool betweenPins = (pointIndex == 2u || HairRodBit(rig.pins, pointIndex - 1u)) && HairRodBit(rig.pins, pointIndex);
        const float strain = restLength > 1.0e-9f && !betweenPins ? distance(state.position, lowerPoint.position) / restLength - 1.0f : 0.0f;
        const float stretch = abs(strain);
        compressionMax = max(compressionMax, -strain);
        const uint bin = HAIR_SIM_METRIC_STRAIN_BIN(stretch);
        strainBins[bin >> 2u] += 1u << ((bin & 3u) * 8u);
        stretchMax = max(stretchMax, stretch);
        stretchSum += stretch;
        const float speed = state.solverSeconds > 0.0f ? distance(state.position, state.solverPrevious) / state.solverSeconds : 0.0f;
        speedMax = max(speedMax, speed);
        speedSum += speed;
        contactPoints += state.guideBlend > 0.0f ? 1u : 0u;
        deviationSum += distance(state.position, state.rigid);
        motion = max(motion, HairGuidePointMotion(state, rootMotion));
        for (uint pending = solidColliders; pending != 0u; pending &= pending - 1u)
        {
            const HairColliderMotion collider = HairColliderOf(firstbitlow(pending));
            float3 nearest;
            float parameter;
            float3 normal;
            clearance = min(clearance, collider.kind == HAIR_COLLIDER_KIND_FIELD
                ? HairColliderGap(collider, state.position, 1.0f, 0.0f, normal, nearest, parameter)
                : HairCapsuleDistance(state.position, collider.a1, collider.b1, collider.radius, nearest, parameter));
        }
        lowerPoint = state;
    }
#if defined(HAIR_SIM_FAST_KERNEL) && defined(HAIR_SIM_LANES_END)
    // Step S17h: the guide's lanes' shares of the collisions' broad-phase check; then only its first lane counts it.
    if (g_FastLanes > 1u)
    {
        broadMisses = HairLaneSumU(broadMisses);
        broadClosest = HairLaneMin(broadClosest);
    }
    if (!HAIR_LANE_LEAD)
    {
        return;
    }
#endif
    const uint metricBase = instanceIndex * HAIR_SIM_METRIC_COUNT;
    const float simulatedPoints = (float)max(pointCount, 3u) - 2.0f;
    // Step S7: the slide kept for the next frame, and the ties' metrics (steps S17c, S17g: the fast solver's too).
    if ((rod || fast) && (instance.simFlags & HAIR_SIM_FLAG_RIG) != 0u)
    {
        guidePoints[base].scratch0 = slide;
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_TIE_CONTAINMENT], asuint(max(tieWorst, 0.0f)));
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_TIE_SLIDE], asuint(abs(slide)));
        if (rig.clampFirst != HAIR_INVALID_INDEX && substepCount != 0u && advance)
        {
            // The last substep's clamp reaction against the weight of the guide's points past the tie (unit masses).
            const float weight = (float)(pointCount - 1u - rig.tiePoint) * length(sim.gravity) * substepSeconds * substepSeconds;
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_TIE_LOAD], (uint)clamp(-clampReaction.y / HAIR_SIM_METRIC_TIE_UNIT + 0.5f, 0.0f, 4.0e6f));
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_TIE_WEIGHT], (uint)clamp(weight / HAIR_SIM_METRIC_TIE_UNIT + 0.5f, 0.0f, 4.0e6f));
        }
    }
    if (HAIR_GUIDE_DEBUG != HAIR_INVALID_INDEX)
    {
        // The guide view (step S4f): HAIR_GUIDE_METRIC_SPEED, _STRAIN, _CONTACT, _SUBSTEPS.
        RWStructuredBuffer<float4> guideDebug = ResourceDescriptorHeap[HAIR_GUIDE_DEBUG];
        guideDebug[instance.guideBase + rank] = float4(speedMax, max(substepStrainMax, stretchMax), (float)contactPoints, (float)(guarded ? guardSubsteps : substepCount));
    }
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUIDES], 1u);
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_MAX], asuint(stretchMax));
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_COMPRESSION_MAX], asuint(compressionMax));
    for (binIndex = 0u; binIndex < HAIR_SIM_METRIC_STRAIN_BINS; ++binIndex)
    {
        const uint count = (strainBins[binIndex >> 2u] >> ((binIndex & 3u) * 8u)) & 0xFFu;
        if (count != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRAIN_HISTOGRAM + binIndex], count);
        }
    }
    // The trace's automatic pick: the first guide that ends a frame above the speed (or, HAIR_SIM_TRACE_MODE_STRAIN, with a
    // segment strained more than traceSpeed) takes the trace, from the next frame.
    const bool traceWanted = (sim.traceMode == HAIR_SIM_TRACE_MODE_AUTO && speedMax > sim.traceSpeed) ||
        (sim.traceMode == HAIR_SIM_TRACE_MODE_STRAIN && stretchMax > sim.traceSpeed);
    if (traceWanted && simTrace[0] == HAIR_SIM_TRACE_STATE_ARMED)
    {
        uint previousState;
        InterlockedCompareExchange(simTrace[0], HAIR_SIM_TRACE_STATE_ARMED, HAIR_SIM_TRACE_STATE_TRACING, previousState);
        if (previousState == HAIR_SIM_TRACE_STATE_ARMED)
        {
            simTrace[1] = instanceIndex;
            simTrace[2] = rank;
            simTrace[3] = pointCount;
            simTrace[4] = 0u;
            simTrace[5] = sim.frameNumber;
        }
    }
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_SUM],
        (uint)min(stretchSum / simulatedPoints / HAIR_SIM_METRIC_STRETCH_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SPEED_MAX], asuint(speedMax));
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SPEED_SUM],
        (uint)min(speedSum / simulatedPoints / HAIR_SIM_METRIC_SPEED_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_DEVIATION_SUM],
        (uint)min(deviationSum / simulatedPoints / HAIR_SIM_METRIC_DEVIATION_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    if (gridPoints != 0u)
    {
        // The collective grid's change (step S5), summed over the guide's points (capped as the sums above are a guide).
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GRID_POINTS], gridPoints);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GRID_PIC_SUM], (uint)min(gridPicSum / HAIR_SIM_METRIC_SPEED_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GRID_PRESSURE_SUM],
            (uint)min(gridPressureSum / HAIR_SIM_METRIC_SPEED_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
    }
    if (airPoints != 0u)
    {
        // Stage 4 M1: where the air reaches (the points a grid shields this frame) and the drag on inner and outer points.
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_POINTS], airPoints);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_FIELD_POINTS], fieldPoints); // stage 4 M2
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_AIR_RELATIVE_MAX], (uint)min(fieldRelativeMax * 1000.0f, 4.0e9f));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_TRANSMITTANCE_SUM], (uint)(airSum / HAIR_SIM_METRIC_AIR_UNIT + 0.5f));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_SQUARES_SUM], (uint)(airSquares / HAIR_SIM_METRIC_AIR_UNIT + 0.5f));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_LEEWARD_POINTS], leewardPoints);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_LEEWARD_SUM], (uint)(leewardSum / HAIR_SIM_METRIC_AIR_UNIT + 0.5f));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_INNER_POINTS], innerPoints);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_INNER_FORCE],
            (uint)min(innerForce / HAIR_SIM_METRIC_AIR_FORCE_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_OUTER_FORCE],
            (uint)min(outerForce / HAIR_SIM_METRIC_AIR_FORCE_UNIT + 0.5f, HAIR_SIM_METRIC_SUM_CAP));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_TAKEN], (uint)(max(airTaken, 0.0f) / HAIR_SIM_METRIC_AIR_NEWTON_UNIT + 0.5f));
        const float frameSeconds = sim.stepSeconds * (float)sim.stepCount;
        if (porousAir && frameSeconds > 0.0f) // stage 4 M3
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_AIR_TAKEN_STEPS],
                asuint((int)clamp(airTakenSteps / frameSeconds / HAIR_SIM_METRIC_AIR_NEWTON_UNIT, -2.0e9f, 2.0e9f)));
        }
    }
    if (solidColliders != 0u && pointCount > 2u)
    {
        const int units = (int)clamp(clearance / HAIR_SIM_METRIC_DISTANCE_UNIT, -2.0e9f, 2.0e9f);
        InterlockedMin(metrics[metricBase + HAIR_SIM_METRIC_COLLIDER_DISTANCE], (uint)units + HAIR_SIM_METRIC_DISTANCE_BIAS);
    }
    if (stretchMax > HAIR_SIM_METRIC_STRETCH_LIMIT)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCHED_GUIDES], 1u);
    }
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_ROOT_SHIFT], asuint(length(rootShift)));
    if (guarded)
    {
        // Step S10e: whether the next frame starts frustrated (HAIR_GUIDE_STATE_FRUSTRATED).
        const uint stored = guidePoints[base].guideState;
        guidePoints[base].guideState = guardFutile ? stored | HAIR_GUIDE_STATE_FRUSTRATED : stored & ~HAIR_GUIDE_STATE_FRUSTRATED;
    }
    InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SUBSTEPS_MAX], guarded ? guardSubsteps : substepCount);
    // Step S10g (measurement): the parts the wave's slowest guide attempted, once a wave; guides ending futile.
    {
        const uint waveParts = WaveActiveMax(guarded ? guardSubsteps + guardRetries : substepCount);
        if (WaveIsFirstLane())
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_WAVE_PARTS], waveParts);
        }
    }
    // Step S12b (measurement): the guide's serial work (HAIR_SIM_METRIC_WORK_*), reduced over the wave first.
    {
        const bool worked = rod && substepCount != 0u;
        const uint parts = !worked ? 0u : guarded ? guardSubsteps + guardRetries + guardSplits : substepCount;
        const uint solves = worked ? workSolves : 0u;
        const uint passes = worked ? workPasses : 0u;
        const uint bound = worked ? workBound : 0u;
        const uint frames = worked ? twistIterations : 0u;
        const uint energy = worked ? workEnergy : 0u;
        const uint sweeps = worked ? workSweeps : 0u;
        const uint pointSweeps = sweeps * pointCount;
        const uint4 maxA = uint4(WaveActiveMax(parts), WaveActiveMax(solves), WaveActiveMax(passes), WaveActiveMax(bound));
        const uint4 maxB = uint4(WaveActiveMax(frames), WaveActiveMax(energy), WaveActiveMax(sweeps), WaveActiveMax(pointSweeps));
        const uint4 sumA = uint4(WaveActiveSum(parts), WaveActiveSum(solves), WaveActiveSum(passes), WaveActiveSum(bound));
        const uint4 sumB = uint4(WaveActiveSum(frames), WaveActiveSum(energy), WaveActiveSum(sweeps), WaveActiveSum(pointSweeps));
        if (WaveIsFirstLane() && maxB.w != 0u)
        {
            const uint workMax = metricBase + HAIR_SIM_METRIC_WORK_MAX;
            const uint workSum = metricBase + HAIR_SIM_METRIC_WORK_SUM;
            InterlockedMax(metrics[workMax + 0u], maxA.x);
            InterlockedMax(metrics[workMax + 1u], maxA.y);
            InterlockedMax(metrics[workMax + 2u], maxA.z);
            InterlockedMax(metrics[workMax + 3u], maxA.w);
            InterlockedMax(metrics[workMax + 4u], maxB.x);
            InterlockedMax(metrics[workMax + 5u], maxB.y);
            InterlockedMax(metrics[workMax + 6u], maxB.z);
            InterlockedMax(metrics[workMax + 7u], maxB.w);
            InterlockedAdd(metrics[workSum + 0u], sumA.x);
            InterlockedAdd(metrics[workSum + 1u], sumA.y);
            InterlockedAdd(metrics[workSum + 2u], sumA.z);
            InterlockedAdd(metrics[workSum + 3u], sumA.w);
            InterlockedAdd(metrics[workSum + 4u], sumB.x);
            InterlockedAdd(metrics[workSum + 5u], sumB.y);
            InterlockedAdd(metrics[workSum + 6u], sumB.z);
            InterlockedAdd(metrics[workSum + 7u], sumB.w);
        }
    }
    if (guarded && guardFutile)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_FUTILE], 1u);
    }
    // Step S11a: guides futile by a squeezed point, and covered guides.
    if (guarded && guardSqueezed)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_SQUEEZED], 1u);
    }
    if (any(covered != 0u))
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_COVERED_GUIDES], 1u);
    }
    if (frameVelocityGuides != 0u) // step S12a
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_FRAME_VELOCITY_GUIDES], 1u);
    }
    if (any(coverPins != 0u)) // step S11e
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_COVER_GUIDES], 1u);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_COVER_POINTS], countbits(coverPins.x) + countbits(coverPins.y));
    }
    // Step S11b: of the guides that took substeps, the colliders their broad phase kept and the substeps the frame asked of each
    // (HAIR_SIM_METRIC_SUBSTEP_BIN); with broad_check, contacts the colliders it left out would have made, and their closest gap.
    if (substepCount != 0u)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_BROAD_GUIDES], 1u);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_BROAD_COLLIDERS], countbits(colliderMask));
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SUBSTEP_BINS + HAIR_SIM_METRIC_SUBSTEP_BIN(substepCount)], 1u);
    }
    if (broadCheck)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_BROAD_MISSES], broadMisses);
        const int units = (int)clamp(broadClosest / HAIR_SIM_METRIC_DISTANCE_UNIT, -2.0e9f, 2.0e9f);
        InterlockedMin(metrics[metricBase + HAIR_SIM_METRIC_BROAD_CLOSEST], (uint)units + HAIR_SIM_METRIC_DISTANCE_BIAS);
    }
    if (guarded)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_SUBSTEPS], guardSubsteps);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_SPLITS], guardSplits);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_RETRIES], guardRetries);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_EXTRA_PASSES], guardExtraPasses);
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_GUARD_CAPPED], guardCapped);
    }
    if (tunnels != 0u)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_TUNNELS], tunnels);
    }
    // Step S12c: segments inside a capsule at the frame's end (count_tunnels), and the segment contacts' pushes.
    if (countTunnels && rod && !asleep && pointCount >= 3u && colliderMask != 0u)
    {
        uint segmentsInside = 0u;
        const float segmentDepth = HairSegmentPenetration(guidePoints, base, pointCount, colliderMask, segmentsInside);
        if (segmentsInside != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SEGMENT_INSIDE], segmentsInside);
            InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SEGMENT_DEPTH], (uint)(segmentDepth / HAIR_SIM_METRIC_DISTANCE_UNIT));
        }
    }
    if (segmentContacts != 0u)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SEGMENT_CONTACTS], segmentContacts);
    }
    if (clampedPoints != 0u)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CLAMPED_POINTS], clampedPoints);
    }
    if (rod)
    {
        if (contactReleases != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_RELEASES], contactReleases);
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_RESOLVES], contactResolves);
        }
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_TWIST_ITERATIONS], twistIterations);
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_TWIST_RESIDUAL], asuint(twistResidual));
        if (contactAdmissions != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_CONTACT_ADMISSIONS], contactAdmissions);
        }
        if (solvePenetration > 0.0f)
        {
            InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SOLVE_PENETRATION], asuint(solvePenetration));
        }
        InterlockedMax(metrics[metricBase + HAIR_SIM_METRIC_SUBSTEP_STRAIN_MAX], asuint(substepStrainMax));
        if (frictionSolve)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_FRICTION_SLIDES], frictionSlides);
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_RELEASES], stretchReleases);
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_FRICTION_OVERSHOOTS], frictionOvershoots);
        }
        if (nonfiniteResets != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_NONFINITE_RESETS], nonfiniteResets);
        }
        if (stretchRaised != 0u)
        {
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_RAISED], stretchRaised);
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_SHORTENED], stretchShortened);
            InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_STRETCH_DISCARDED], stretchDiscarded);
        }
    }
    if (reset)
    {
        InterlockedAdd(metrics[metricBase + (keepShape ? HAIR_SIM_METRIC_RESUMED_GUIDES : HAIR_SIM_METRIC_RESET_GUIDES)], 1u);
    }
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_LEVEL_GUIDES + min(binding.level, HAIR_MAX_GUIDE_LEVELS - 1u)], 1u);
    InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_SIMULATED_POINTS], pointCount);
    if (asleep || wasAsleep)
    {
        InterlockedAdd(metrics[metricBase + (asleep ? HAIR_SIM_METRIC_SLEEPING_GUIDES : HAIR_SIM_METRIC_WOKEN_GUIDES)], 1u);
    }
    if (promoted)
    {
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_PROMOTED_GUIDES], 1u);
    }
    if ((guideState & (HAIR_GUIDE_STATE_PROMOTING | HAIR_GUIDE_STATE_DEMOTING)) != 0u)
    {
        // The guide-level pass pulls it toward its evaluated state yet, and measures its motion after that.
        InterlockedAdd(metrics[metricBase + HAIR_SIM_METRIC_BLENDING_GUIDES], 1u);
    }
    else
    {
        InterlockedMax(metrics[metricBase + ((guideState & HAIR_GUIDE_STATE_CHANGED) != 0u
            ? HAIR_SIM_METRIC_TRANSITION_MOTION : HAIR_SIM_METRIC_STEADY_MOTION)], asuint(motion));
    }
