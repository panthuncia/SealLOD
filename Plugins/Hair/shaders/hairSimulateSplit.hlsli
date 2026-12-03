#ifndef HAIR_SIMULATE_SPLIT_HLSLI
#define HAIR_SIMULATE_SPLIT_HLSLI

// Step S15a (docs/hair.md, "The split kernels"): the team kernel's frame (hairSimulateTeam.hlsli) as a chain of kernels, so that each
// phase gets its own register allocation; the group's state lies in memory between them (hairSimulateSplitState.hlsli). The phases'
// text is the team kernel's part loop cut where it takes a group barrier, generated from that loop by hair_tools/hairS15a/gen_split.py
// (change the team kernel's loop and regenerate): HairSplitPartStart (the part's decision, kept state, kinematic points and pins,
// integration, the guard's forecast and restore, shape pull and projection, frames carried), HairSplitPartSolve (the banded solves),
// HairSplitPartPasses (the collision and stretch passes, the bound, the guard's extra passes), HairSplitPartEnd (the substep-end
// strain, the guard's retry, the frames' update, the next part). Kernels: hairSimulateSplitKernels.hlsli. Compiled with HAIR_SIM_SPLIT;
// team_sort and team_costly do not apply (no sorted collision work).

// What every phase works with (its group's instance; the team kernel's names).
#define HAIR_SPLIT_PREAMBLE \
    StructuredBuffer<HairInstanceGPU> instances = ResourceDescriptorHeap[HAIR_INSTANCES]; \
    StructuredBuffer<HairSimGroup> simGroups = ResourceDescriptorHeap[HAIR_SIM_GROUPS]; \
    StructuredBuffer<HairSimFrameGPU> simFrame = ResourceDescriptorHeap[HAIR_SIM_FRAME]; \
    RWStructuredBuffer<HairGuidePoint> guidePoints = ResourceDescriptorHeap[HAIR_GUIDE_POINTS]; \
    RWStructuredBuffer<float4> simScratch = ResourceDescriptorHeap[HAIR_SIM_SCRATCH]; \
    RWStructuredBuffer<float4> guideFrames = ResourceDescriptorHeap[HAIR_GUIDE_FRAMES]; \
    StructuredBuffer<HairGuideRodRest> rodRests = ResourceDescriptorHeap[HAIR_GUIDE_ROD_REST]; \
    StructuredBuffer<float4> guideRest = ResourceDescriptorHeap[HAIR_GUIDE_REST_POINTS]; \
    RWStructuredBuffer<uint> simTrace = ResourceDescriptorHeap[HAIR_SIM_TRACE]; \
    const uint instanceIndex = simGroups[HAIR_SIM_GROUP_FIRST + groupId.x].instanceIndex; \
    const HairInstanceGPU instanceStart = instances[instanceIndex]; \
    const HairSimFrameGPU simStart = simFrame[0]; \
    const uint colliderCount = min(instanceStart.colliderListCount, HAIR_MAX_COLLIDERS_PER_INSTANCE); \
    const bool advance = simStart.stepCount != 0u; \
    const float shapeCompliance = simStart.shapeCompliance; \
    const bool goalOutside = (simStart.testFlags & HAIR_SIM_TEST_GOAL_OUTSIDE) != 0u; \
    const bool countTunnels = (simStart.testFlags & HAIR_SIM_TEST_COUNT_TUNNELS) != 0u && advance; \
    const bool framesSettle = (simStart.testFlags & HAIR_SIM_TEST_FRAMES_SETTLE) != 0u; \
    const bool stretchSkip = (simStart.testFlags & HAIR_SIM_TEST_STRETCH_SKIP) != 0u; \
    const uint slotMine = groupIndex; \
    const uint slotSafe = min(groupIndex, HAIR_TEAM_GUIDES - 1u); \
    const bool guideThread = groupIndex < HAIR_TEAM_GUIDES; \
    const bool headPosed = gsT_HeadPosed != 0u; \
    const bool sorted = false

// The part's start, up to the frames carried (the team kernel's loop head, steps 1, 2r, 2g, 3 and 4r's carry). False: the group has no
// guide with a part left.
bool HairSplitPartStart(uint3 groupId, uint groupIndex)
{
    HAIR_SPLIT_PREAMBLE;
    bool running = guideThread && t_running != 0u;
        if (running)
        {
            running = t_guarded ? t_tick < t_tickTotal : t_substep < t_substepCount;
        }
        HairTeamList(running, slotMine, t_pointCount, groupIndex);
        if (gsT_ListCount == 0u)
        {
            return false;
        }
        // (A part of many guides keeps the serial sweeps on each guide's thread: the lanes are busy with the points anyway, and the
        // cooperative sweeps' rounds, barriers and recomputed rows cost more than they hide; HAIR_TEAM_COOPERATIVE.)
        bool cooperative = gsT_ListCount <= HAIR_TEAM_COOPERATIVE;

        // The part's start (the guide's thread; HairSimulate's loop head).
        uint tickEnd = 0u;
        float frameShare = 0.0f;
        bool lastSubstep = false;
        float previousFrameShare = 0.0f;
        float substepDivisor = 1.0f;
        HairQuat substepRoot = HairQuatIdentity();
        uint decide = 0u;
        if (groupIndex < HAIR_TEAM_GUIDES && !running)
        {
            gsT_Flags[slotMine] = 0u;
        }
        if (running)
        {
            const bool guarded = t_guarded;
            tickEnd = t_tick + t_ticks;
            frameShare = guarded ? (float)tickEnd / (float)t_tickTotal : (float)(t_substep + 1u) / (float)t_substepCount;
            lastSubstep = guarded ? tickEnd == t_tickTotal : t_substep + 1u == t_substepCount;
            substepDivisor = guarded ? (float)t_tickTotal / (float)t_ticks : (float)max(t_substepCount, 1u);
            if (guarded)
            {
                t_substepSeconds = t_guardFrameSeconds * ((float)t_ticks / (float)t_tickTotal);
                t_dragShare = 1.0f - exp(-t_drag * t_substepSeconds);
                t_alongDragShare = 1.0f - exp(-0.5f * t_drag * t_substepSeconds);
                const HairSimFrameGPU sim = simFrame[0];
                t_gravityStep = sim.gravity * (t_substepSeconds * t_substepSeconds);
                t_stretchCompliance = sim.stretchCompliance / (t_substepSeconds * t_substepSeconds);
                t_carried = (1.0f - saturate(sim.inertiaScale)) * ((float)t_ticks / (float)t_tickTotal);
                ++t_workSweeps; // (the kept state: below, by every thread)
                t_slideSaved = t_slide;
                t_airTakenSaved = t_airTakenSteps;
            }
            const float simTime = simFrame[0].time;
            const float time = guarded ? simTime + t_guardFrameSeconds * ((float)tickEnd / (float)t_tickTotal)
                                       : simTime + (float)(t_substep + 1u) * t_substepSeconds;
            previousFrameShare = guarded ? (float)t_tick / (float)t_tickTotal : (float)t_substep / (float)t_substepCount;
            const HairRodPose headPose = HairRodPoseLerp(HairTeamHeadStart(slotMine), HairTeamHeadEnd(), frameShare);
            substepRoot = HairQuatNlerp(HairTeamLoadRootRotation(simScratch, t_base, true), HairTeamLoadRootRotation(simScratch, t_base, false), frameShare);
            const bool forecast = guarded && t_advance && t_ticks > HAIR_ROD_GUARD_FORECAST_TICKS &&
                HairRodGuardMayHalve(t_guardSplits + t_guardRetries, t_guardFutile, t_askedSubsteps);
            gsT_Flags[slotMine] = HAIR_TEAM_RUN | (guarded ? HAIR_TEAM_GUARDED : 0u) | (lastSubstep ? HAIR_TEAM_LAST : 0u) |
                (forecast ? HAIR_TEAM_FORECAST : 0u);
            gsT_Part[slotMine] = float4(frameShare, previousFrameShare, substepDivisor, t_substepSeconds);
            gsT_Drag[slotMine] = float4(t_dragShare, t_alongDragShare, t_carried, time);
            gsT_PoseR[slotMine] = float4(headPose.rotation.v, headPose.rotation.w);
            gsT_PoseT[slotMine] = float4(headPose.translation, headPose.scale);
            gsT_Root[slotMine] = float4(substepRoot.v, substepRoot.w);
            gsT_Split[slotMine] = 0u;
            decide = forecast ? HAIR_TEAM_ANY_FORECAST : 0u;
        }
        decide = HairTeamAny(decide, groupIndex);
        const uint taskRounds = (gsT_ListCount * gsT_Stride + HAIR_TEAM_THREADS - 1u) / HAIR_TEAM_THREADS;
        uint t0;

        // 1. Every point: the guard's kept state, the kinematic points and the pins (HairSimulate's steps 1 and S7's).
        for (t0 = 0u; t0 < taskRounds; ++t0)
        {
            uint slot;
            uint i;
            if (!HairTeamTask(t0, groupIndex, false, slot, i))
            {
                continue;
            }
            const uint base = gsT_Base[slot];
            const uint n = gsT_Count[slot];
            const uint flags = gsT_Flags[slot];
            HairGuidePoint state = guidePoints[base + i];
            if ((flags & HAIR_TEAM_GUARDED) != 0u)
            {
                const uint keep = HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_GUARD;
                simScratch[keep] = float4(state.position, state.solverSeconds);
                simScratch[keep + 1u] = float4(state.solverPrevious, state.guideBlend);
                simScratch[keep + 2u] = i + 1u < n ? guideFrames[2u * (base + i)] : float4(0.0f, 0.0f, 0.0f, 1.0f);
            }
            const float4 part = gsT_Part[slot];
            const float share = part.x;
            const bool last = (flags & HAIR_TEAM_LAST) != 0u;
            const HairRodPose headStart = HairTeamHeadStart(slot);
            const HairRodPose headEnd = HairTeamHeadEnd();
            const HairRodPose headPose = HairTeamHeadPose(slot);
            if (i < 2u)
            {
                state.solverPrevious = state.position;
                state.position = headPosed ? (!last ? HairRodPosePoint(headStart, headEnd, headPose, state.previousPosition, state.rigid, share) : state.rigid)
                                           : lerp(state.previousPosition, state.rigid, share);
                guidePoints[base + i] = state;
                continue;
            }
            const uint2 pins = gsT_Pins[slot];
            if (!HairRodBit(pins, i))
            {
                continue;
            }
            const float3 rootShift = gsT_Shift[slot].xyz;
            state.solverPrevious = state.position;
            if (HairRodBit(gsT_Covered[slot], i))
            {
                // Step S11a: a covered point keeps its offset from its rigid pose on the root's frame.
                const float3 coverEnd = HairCoverEnd(state, state.previousPosition, rootShift, headStart, headEnd, headPosed);
                state.position = headPosed ? (!last ? HairRodPosePoint(headStart, headEnd, headPose, state.previousPosition, coverEnd, share) : coverEnd)
                                           : lerp(state.previousPosition, coverEnd, share);
                state.solverSeconds = part.w;
                guidePoints[base + i] = state;
                continue;
            }
            if (HairRodBit(gsT_CoverPins[slot], i))
            {
                // Step S11e: a point a cover pins, along its carrier's pose path.
                HairTeamColliderShift(slot);
                const HairInstanceGPU instance = instances[instanceIndex];
                const uint coverPhase = n >= 3u && instance.coverPinBase != HAIR_INVALID_INDEX &&
                    (instance.coverSlot < colliderCount || (instance.coverFlags & HAIR_COVER_RELEASE) != 0u) ? instance.coverFlags & HAIR_COVER_PHASES : 0u;
                HairRodPose coverStart;
                HairRodPose coverEnd;
                bool coverPosed;
                bool coverMoved;
                HairTeamCover(instance, colliderCount, rootShift, coverStart, coverEnd, coverPosed, coverMoved);
                const float3 pinEnd = HairCoverPinEnd(instance, coverPhase, state, coverStart, coverEnd, coverMoved, instance.coverSlot < colliderCount,
                    rootShift, headStart, headEnd, headPosed);
                if (last)
                {
                    state.position = pinEnd;
                }
                else if (coverPhase != HAIR_COVER_HELD)
                {
                    state.position = headPosed ? HairRodPosePoint(headStart, headEnd, headPose, state.previousPosition, pinEnd, share)
                                               : lerp(state.previousPosition, pinEnd, share);
                }
                else if (coverPosed)
                {
                    state.position = HairRodPosePoint(coverStart, coverEnd, HairRodPoseLerp(coverStart, coverEnd, share), state.previousPosition, pinEnd, share);
                }
                else
                {
                    state.position = lerp(state.previousPosition, pinEnd, share);
                }
                state.solverSeconds = part.w;
                guidePoints[base + i] = state;
                continue;
            }
            state.position = headPosed ? HairRodPosePoint(headStart, headEnd, headPose, state.previousRigid + rootShift, state.rigid, share)
                                       : lerp(state.previousRigid + rootShift, state.rigid, share);
            state.solverSeconds = part.w;
            guidePoints[base + i] = state;
        }
        AllMemoryBarrierWithGroupSync();

        // 2r. The integration (each point's parent as the substep starts: read before it moves). Step S13c: each thread takes a run of
        //     taskRounds consecutive tasks, a guide's points from the tip, so a point's parent is the next task of the same run, read before
        //     the run's thread moves it; only the run's last task's parent (the next run's first) is read before the one barrier (S12d's
        //     rounds of HAIR_TEAM_THREADS tasks took a barrier each).
        if (advance)
        {
            const uint runFirst = groupIndex * taskRounds;
            float3 runLastParent = float3(0.0f, 0.0f, 0.0f);
            {
                uint slot;
                uint i;
                if (taskRounds != 0u && HairTeamTaskAt(runFirst + taskRounds - 1u, true, slot, i) && i >= 2u && !HairRodBit(gsT_Pins[slot], i))
                {
                    const HairGuidePoint parent = guidePoints[gsT_Base[slot] + i - 1u];
                    runLastParent = i == 2u || HairRodBit(gsT_Pins[slot], i - 1u) ? parent.solverPrevious : parent.position;
                }
            }
            AllMemoryBarrierWithGroupSync();
            for (t0 = 0u; t0 < taskRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTaskAt(runFirst + t0, true, slot, i) || i < 2u || HairRodBit(gsT_Pins[slot], i))
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                float3 parentPosition = runLastParent;
                if (t0 + 1u < taskRounds)
                {
                    const HairGuidePoint parent = guidePoints[base + i - 1u];
                    parentPosition = i == 2u || HairRodBit(gsT_Pins[slot], i - 1u) ? parent.solverPrevious : parent.position;
                }
                const float4 part = gsT_Part[slot];
                const float4 dragPart = gsT_Drag[slot];
                const float substepSeconds = part.w;
                const HairSimFrameGPU sim = simFrame[0];
                const HairAirSource airSource = HairMakeAirSource(sim, HAIR_WIND_FRAME, instanceIndex);
                const float3 rootStep = guidePoints[base].position - guidePoints[base].solverPrevious;
                const float limit = sim.maxSpeed * substepSeconds;
                HairGuidePoint state = guidePoints[base + i];
                float3 step = state.solverSeconds > 0.0f
                    ? (state.position - state.solverPrevious) * (substepSeconds / state.solverSeconds)
                    : float3(0.0f, 0.0f, 0.0f);
                const float3 tangent = HairSafeNormalize(state.position - parentPosition, gsT_Fallback[slot].xyz);
                const float3 air = HairAirVelocity(sim, airSource, state.position, dragPart.w, part.x);
                const float3 relative = air * substepSeconds - step;
                const float3 relativeAlong = tangent * dot(relative, tangent);
                step += (relative - relativeAlong) * dragPart.x + relativeAlong * dragPart.y;
                const float3 relativeStep = step - rootStep;
                const float relativeLength = length(relativeStep);
                if (sim.maxSpeed > 0.0f && relativeLength > limit)
                {
                    step = rootStep + relativeStep * (limit / relativeLength);
                    InterlockedAdd(gsT_Clamped[slot], 1u);
                }
                const float3 inertia = (state.rigid - state.previousRigid - gsT_Shift[slot].xyz) * dragPart.z;
                const float3 gravityStep = sim.gravity * (substepSeconds * substepSeconds);
                state.solverPrevious = state.position + inertia;
                state.solverSeconds = substepSeconds;
                state.position += step + gravityStep + inertia;
                guidePoints[base + i] = state;
            }
            AllMemoryBarrierWithGroupSync();
        }
        if (running && t_advance)
        {
            t_workSweeps += 1u + (t_guarded && t_ticks > HAIR_ROD_GUARD_FORECAST_TICKS ? 1u : 0u); // the integration and the forecast
        }

        // 2g. The guard's forecast (S10a): a free point whose move this part differs from its parent's by more than
        //     HAIR_ROD_GUARD_FORECAST of their rest edge takes the part back, halved.
        if ((decide & HAIR_TEAM_ANY_FORECAST) != 0u)
        {
            for (t0 = 0u; t0 < taskRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTask(t0, groupIndex, false, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_FORECAST) == 0u)
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const HairGuidePoint parent = guidePoints[base + i - 1u];
                const HairGuidePoint state = guidePoints[base + i];
                const float3 parentMove = parent.position - simScratch[HairRodScratchSlot(base + i - 1u) + HAIR_ROD_SCRATCH_GUARD].xyz;
                const float3 move = state.position - simScratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_GUARD].xyz;
                if (HairRodGuardSplits(move, parentMove, length(state.rigid - parent.rigid)))
                {
                    InterlockedOr(gsT_Split[slot], 1u);
                }
            }
            AllMemoryBarrierWithGroupSync();
        }
        bool stepping = running;
        bool restoring = false;
        if (running && (gsT_Flags[slotMine] & HAIR_TEAM_FORECAST) != 0u && gsT_Split[slotMine] != 0u)
        {
            ++t_workSweeps;
            t_airTakenSteps = t_airTakenSaved;
            t_ticks /= 2u;
            ++t_guardSplits;
            gsT_Flags[slotMine] = (gsT_Flags[slotMine] & ~HAIR_TEAM_RUN) | HAIR_TEAM_RESTORE;
            stepping = false;
            restoring = true;
        }
        decide = HairTeamAny((stepping ? HAIR_TEAM_ANY_STEP : 0u) | (restoring ? HAIR_TEAM_ANY_RESTORE : 0u), groupIndex);

        const uint sortedRounds = taskRounds;

        // 3, 4r. A part taken back: every point to its kept state. Otherwise, from point 2: the shape pull toward the rigid pose, then
        //        the colliders projected (each push out starts the point's normal reaction).
        if ((decide & HAIR_TEAM_ANY_RESTORE) != 0u)
        {
            for (t0 = 0u; t0 < taskRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTask(t0, groupIndex, false, slot, i) || (gsT_Flags[slot] & HAIR_TEAM_RESTORE) == 0u)
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const uint keep = HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_GUARD;
                HairGuidePoint kept = guidePoints[base + i];
                const float4 a = simScratch[keep];
                const float4 b = simScratch[keep + 1u];
                kept.position = a.xyz;
                kept.solverSeconds = a.w;
                kept.solverPrevious = b.xyz;
                kept.guideBlend = b.w;
                guidePoints[base + i] = kept;
                if (i + 1u < gsT_Count[slot])
                {
                    guideFrames[2u * (base + i)] = simScratch[keep + 2u];
                }
            }
        }
        if ((decide & HAIR_TEAM_ANY_STEP) != 0u && advance)
        {
            for (t0 = 0u; t0 < sortedRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamSortedTask(t0, groupIndex, sorted, slot, i))
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const uint n = gsT_Count[slot];
                const uint flags = gsT_Flags[slot];
                if ((flags & HAIR_TEAM_RUN) == 0u || !advance || i < 2u)
                {
                    continue;
                }
                if (HairRodBit(gsT_Pins[slot], i))
                {
                    // Step S7: a pin has no contact; its scratch row holds nothing.
                    simScratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_HELD] = float4(0.0f, 0.0f, 0.0f, 0.0f);
                    guidePoints[base + i].guideBlend = 0.0f;
                    continue;
                }
                HairTeamColliderShift(slot);
                const float4 part = gsT_Part[slot];
                const float share = part.x;
                const float margin = gsT_Fallback[slot].w;
                const uint colliderMask = gsT_Mask[slot];
                HairGuidePoint state = guidePoints[base + i];
                float3 position = state.position;
                if (shapeCompliance > 0.0f)
                {
                    const float along = (float)i / (float)(n - 1u);
                    const float compliance = shapeCompliance * along * along / (part.w * part.w);
                    const float3 rootShift = gsT_Shift[slot].xyz;
                    float3 goal = headPosed ? HairRodPosePoint(HairTeamHeadStart(slot), HairTeamHeadEnd(), HairTeamHeadPose(slot), state.previousRigid + rootShift, state.rigid, share)
                                            : lerp(state.previousRigid + rootShift, state.rigid, share);
                    if (goalOutside)
                    {
                        goal = HairRodGoalOutside(goal, colliderMask, share, margin);
                    }
                    position = position + (goal - position) / (1.0f + compliance);
                }
                const float3 integrated = position;
                float reaction = 0.0f;
                uint misses = 0u;
                float closest = 1.0e6f;
                HairBroadCheck(gsT_Unmasked[slot], position, share, margin, misses, closest);
                uint tunnels = 0u;
                for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
                {
                    const uint colliderIndex = firstbitlow(pending);
                    if (!countTunnels && gs_HairColliders[colliderIndex].kind != HAIR_COLLIDER_KIND_FIELD && HairColliderFar(colliderIndex, position, margin))
                    {
                        continue;
                    }
                    const HairColliderMotion motion = HairColliderOf(colliderIndex);
                    if (motion.kind == HAIR_COLLIDER_KIND_FIELD)
                    {
                        float3 entry;
                        float3 entryNormal;
                        if (HairFieldPathCrossed(motion, state.solverPrevious, position, share, margin, entry, entryNormal))
                        {
                            position = entry;
                            tunnels += countTunnels ? 1u : 0u;
                        }
                    }
                    float3 normal;
                    float3 surface;
                    float parameter;
                    const float gap = HairColliderGap(motion, position, share, margin, normal, surface, parameter);
                    if (motion.kind == HAIR_COLLIDER_KIND_CAPSULE && countTunnels)
                    {
                        float3 tunnelA;
                        float3 tunnelB;
                        float3 endA;
                        float3 endB;
                        HairColliderEnds(motion, part.y, tunnelA, tunnelB);
                        HairColliderEnds(motion, share, endA, endB);
                        if (HairTunnelled(state.solverPrevious, integrated, tunnelA, tunnelB, endA, endB, motion.radius))
                        {
                            ++tunnels;
                        }
                    }
                    if (gap < 0.0f)
                    {
                        position = surface;
                        reaction -= gap;
                    }
                }
                if (misses != 0u)
                {
                    InterlockedAdd(gsT_Misses[slot], misses);
                }
                if (closest < 1.0e6f)
                {
                    InterlockedMin(gsT_Closest[slot], HairTeamOrdered(closest));
                }
                if (tunnels != 0u)
                {
                    InterlockedAdd(gsT_Tunnels[slot], tunnels);
                }
                simScratch[HairRodScratchSlot(base + i) + HAIR_ROD_SCRATCH_HELD] = float4(0.0f, 0.0f, 0.0f, 0.0f);
                state.position = position;
                state.guideBlend = reaction;
                guidePoints[base + i] = state;
            }
            AllMemoryBarrierWithGroupSync();
        }

        // 4r. The frames carried onto their segments (HairRodCarryFrames), then the guide's banded solves on its thread.
        if ((decide & HAIR_TEAM_ANY_STEP) != 0u && advance)
        {
            for (t0 = 0u; t0 < taskRounds; ++t0)
            {
                uint slot;
                uint k;
                if (!HairTeamTask(t0, groupIndex, false, slot, k) || (gsT_Flags[slot] & HAIR_TEAM_RUN) == 0u || k + 1u >= gsT_Count[slot])
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const uint rest = gsT_Rest[slot];
                const float3 restAt = guideRest[rest + k].xyz;
                const float3 restNext = guideRest[rest + k + 1u].xyz;
                const float3 at = guidePoints[base + k].position;
                const float3 next = guidePoints[base + k + 1u].position;
                const float3 restDirection = HairSfNormalize(restNext - restAt, gsT_Fallback[slot].xyz);
                HairQuat frame = HairQuatMake(gsT_Root[slot].xyz, gsT_Root[slot].w);
                if (k != 0u)
                {
                    frame = HairRodLoadFrame(guideFrames, base + k, 0u);
                }
                const float3 direction = HairSfNormalizeOrTurned(next - at, frame, restDirection);
                HairRodStoreFrame(guideFrames, base + k, 0u, HairRodTransportFrame(frame, restDirection, direction));
            }
            AllMemoryBarrierWithGroupSync();
        }
    if (guideThread)
    {
        t_running = running ? 1u : 0u;
        t_stepping = stepping ? 1u : 0u;
        t_tickEnd = tickEnd;
    }
    return true;
}

// The banded solves (4r after the carry). kinds: 1 the cooperative solve (a part of few guides or long ones), 2 the serial solve on the
// guides' threads, 3 both (a compile-time constant).
void HairSplitPartSolve(uint3 groupId, uint groupIndex, uint kinds)
{
    HAIR_SPLIT_PREAMBLE;
    const bool stepping = guideThread && t_stepping != 0u;
    const bool cooperative = gsT_ListCount <= HAIR_TEAM_COOPERATIVE;
    const float frameShare = gsT_Part[slotSafe].x;
    const uint decide = HairTeamAny(stepping ? HAIR_TEAM_ANY_STEP : 0u, groupIndex);
        if ((decide & HAIR_TEAM_ANY_STEP) != 0u && advance)
        {
            // (Step S13c: a part whose longest guide has HAIR_TEAM_SOLVE_LONG points or more takes the cooperative solve whatever its guides:
            // the serial solve's chain is long there, and its per-point rows and contacts over all the lanes pay; the stretch passes and
            // the frames' update stay on the guide threads, where the cooperative forms measured slower with many guides.)
            if ((cooperative || gsT_Stride >= HAIR_TEAM_SOLVE_LONG) && (kinds & 1u) != 0u)
            {
                if (stepping)
                {
                    t_workSweeps += 3u; // the shape pull, the projection and the frames carried
                }
                HairTeamSolve(groupIndex, stepping, t_workSweeps, t_workSolves, t_contactReleases, t_contactResolves, t_contactAdmissions, guidePoints,
                    simScratch, guideFrames, rodRests, guideRest);
            }
            else if (stepping && (kinds & 2u) != 0u && !(cooperative || gsT_Stride >= HAIR_TEAM_SOLVE_LONG))
            {
                HairTeamColliderShift(slotMine);
                HairRootFollow fallbackFollow = (HairRootFollow)0; // (the solve's diagonal rows keep the rigid poses: only the fallback axis)
                fallbackFollow.basis[2] = gsT_Fallback[slotMine].xyz;
                t_workSweeps += 3u; // the shape pull, the projection and the frames carried
                HairRodReleased released;
                released.a = uint2(0u, 0u);
                released.b = uint2(0u, 0u);
                released.held = uint2(0u, 0u);
                released.slid = uint2(0u, 0u);
                uint substepAdmissions = 0u;
                uint overshoots = t_frictionOvershoots;
                float3 clampReaction = t_clampReaction;
                for (uint solve = 0u; solve < HAIR_ROD_CONTACT_SOLVES; ++solve)
                {
                    const uint releases = HairRodSolve(guidePoints, simScratch, guideFrames, rodRests, guideRest, t_restBase, t_base, t_restBase, t_pointCount,
                        fallbackFollow, fallbackFollow, HairTeamSolveParameters(slotMine), gsT_Mask[slotMine], frameShare, simTrace, HAIR_INVALID_INDEX, released,
                        solve + 1u == HAIR_ROD_CONTACT_SOLVES, substepAdmissions, overshoots, gsT_Pins[slotMine], HAIR_INVALID_INDEX, 0u, clampReaction, true);
                    ++t_workSolves;
                    t_workSweeps += 2u;
                    if (releases == 0u)
                    {
                        break;
                    }
                    t_contactReleases += releases;
                    ++t_contactResolves;
                    HairRodUndoSolve(guidePoints, simScratch, t_base, t_pointCount, released, false);
                    ++t_workSweeps;
                }
                t_frictionOvershoots = overshoots;
                t_clampReaction = clampReaction;
                t_contactAdmissions += substepAdmissions;
            }
        }
}

// The collision and stretch passes (5, 6).
void HairSplitPartPasses(uint3 groupId, uint groupIndex)
{
    HAIR_SPLIT_PREAMBLE;
    const bool stepping = guideThread && t_stepping != 0u;
    const bool cooperative = gsT_ListCount <= HAIR_TEAM_COOPERATIVE;
    const uint taskRounds = (gsT_ListCount * gsT_Stride + HAIR_TEAM_THREADS - 1u) / HAIR_TEAM_THREADS;
    const uint sortedRounds = taskRounds;
    uint t0;
        // 5, 6. Collide and solve stretch, three times (and the guard's extra passes), then collide once more.
        uint lastPass = HAIR_STRETCH_PASSES;
        float guardWorst = 0.0f;
        bool inPasses = stepping;
        if (stepping)
        {
            gsT_LastPass[slotMine] = lastPass;
            gsT_Flags[slotMine] |= HAIR_TEAM_PASS;
        }
        for (uint pass = 0u;; ++pass)
        {
            if (HairTeamAny(inPasses ? 1u : 0u, groupIndex) == 0u)
            {
                break;
            }
            for (t0 = 0u; t0 < sortedRounds; ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamSortedTask(t0, groupIndex, sorted, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_PASS) == 0u || HairRodBit(gsT_Pins[slot], i))
                {
                    continue; // (step S7: pins are not collided)
                }
                const uint colliderMask = gsT_Mask[slot];
                const uint unmasked = gsT_Unmasked[slot];
                if ((colliderMask | unmasked) == 0u)
                {
                    continue;
                }
                HairTeamColliderShift(slot);
                const uint base = gsT_Base[slot];
                const float4 part = gsT_Part[slot];
                const float share = part.x;
                const float margin = gsT_Fallback[slot].w;
                const uint guideLast = gsT_LastPass[slot];
                HairGuidePoint state = guidePoints[base + i];
                bool moved = false;
                float3 contactNormal = float3(0.0f, 0.0f, 0.0f);
                uint contactCollider = 0u;
                uint misses = 0u;
                float closest = 1.0e6f;
                HairBroadCheck(unmasked, state.position, share, margin, misses, closest);
                float penetration = 0.0f;
                for (uint pending = colliderMask; pending != 0u; pending &= pending - 1u)
                {
                    const uint colliderIndex = firstbitlow(pending);
                    if (HairColliderFar(colliderIndex, state.position, margin + HAIR_ROD_CONTACT_BAND))
                    {
                        continue;
                    }
                    const HairColliderMotion motion = HairColliderOf(colliderIndex);
                    float3 normal;
                    float3 surface;
                    float parameter;
                    const float gap = HairColliderGap(motion, state.position, share, margin, normal, surface, parameter);
                    if (gap <= HAIR_ROD_CONTACT_BAND && dot(contactNormal, contactNormal) == 0.0f)
                    {
                        contactNormal = normal;
                        contactCollider = colliderIndex;
                    }
                    if (gap >= 0.0f)
                    {
                        continue;
                    }
                    state.position = surface;
                    moved = true;
                    state.guideBlend -= gap;
                    if (pass == 0u)
                    {
                        penetration = max(penetration, -gap);
                    }
                }
                if (advance && dot(contactNormal, contactNormal) > 0.0f && (pass == 0u || pass == guideLast))
                {
                    const HairColliderMotion contactMotion = HairColliderOf(contactCollider);
                    const float3 surfaceStep = HairColliderSurfaceStep(contactMotion, state.position, part.y, share, part.z) +
                        HairColliderDeformStep(contactMotion, state.position, share, part.z);
                    const float3 relative = state.position - state.solverPrevious - surfaceStep;
                    if (pass == 0u && state.guideBlend > 0.0f)
                    {
                        state.position += HairRodFrictionMove(relative, contactNormal, state.guideBlend, gsT_Material[slot].x, gsT_Material[slot].y);
                    }
                    if (pass == guideLast)
                    {
                        state.solverPrevious += contactNormal * min(dot(relative, contactNormal), 0.0f);
                    }
                    moved = true;
                }
                if (moved)
                {
                    guidePoints[base + i] = state;
                    if (stretchSkip)
                    {
                        InterlockedOr(gsT_Flags[slot], HAIR_TEAM_COLLIDED);
                    }
                }
                if (misses != 0u)
                {
                    InterlockedAdd(gsT_Misses[slot], misses);
                }
                if (closest < 1.0e6f)
                {
                    InterlockedMin(gsT_Closest[slot], HairTeamOrdered(closest));
                }
                if (penetration > 0.0f)
                {
                    InterlockedMax(gsT_Penetration[slot], asuint(penetration));
                }
            }
            AllMemoryBarrierWithGroupSync();
            bool stretching = false;
            if (inPasses)
            {
                ++t_workSweeps; // the collision
                if (pass == lastPass)
                {
                    gsT_Flags[slotMine] &= ~HAIR_TEAM_PASS;
                    inPasses = false;
                }
                else
                {
                    ++t_workPasses;
                    t_workSweeps += 2u; // the stretch pass's elimination and back substitution
                    stretching = true;
                    gsT_Flags[slotMine] = (gsT_Flags[slotMine] & ~(HAIR_TEAM_BOUND | HAIR_TEAM_MEASURE | HAIR_TEAM_TRIAL)) | HAIR_TEAM_STRETCH;
                    gsT_Strain[slotMine] = 0u;
                    gsT_Material[slotMine].z = t_stretchCompliance;
                }
            }
            // (Step S13b: with team_parallel's in-wave passes every part takes them, whatever its guides.)
            if (!cooperative && !(HAIR_TEAM_PARALLEL_STRETCH && HairTeamWaveFits()))
            {
                if (stretching)
                {
                    // Step S16b (rod_stretch_skip): a pass after the first is left out while the last left the guide's strain at rounding level
                    // and no collision pass has moved it since.
                    const bool skipPass = stretchSkip && pass != 0u && t_passStrainAfter <= HAIR_ROD_STRETCH_SKIP &&
                        (gsT_Flags[slotMine] & HAIR_TEAM_COLLIDED) == 0u;
                    gsT_Flags[slotMine] &= ~HAIR_TEAM_COLLIDED;
                    if (skipPass)
                    {
                        --t_workPasses;
                        t_workSweeps -= 2u;
                    }
                    else
                    {
                        HairTeamStretchPass(guidePoints, simScratch, pass, slotMine);
                    }
                    if (t_guarded && !t_guardFutile && pass + 1u >= HAIR_STRETCH_PASSES)
                    {
                        const float next = HairRodGuardStrain(guidePoints, t_base, t_pointCount, gsT_Pins[slotMine]);
                        ++t_workSweeps;
                        const bool progress = pass + 1u == HAIR_STRETCH_PASSES || next < guardWorst * HAIR_ROD_GUARD_PROGRESS;
                        guardWorst = next;
                        if (progress && next > HAIR_ROD_GUARD_TOLERANCE && pass + 1u < HAIR_STRETCH_PASSES + HAIR_ROD_GUARD_EXTRA_PASSES)
                        {
                            lastPass = pass + 2u;
                            ++t_guardExtraPasses;
                        }
                    }
                    gsT_Flags[slotMine] &= ~HAIR_TEAM_STRETCH;
                    gsT_LastPass[slotMine] = lastPass;
                }
                continue;
            }
            if (HairTeamAny(stretching ? 1u : 0u, groupIndex) == 0u)
            {
                continue;
            }

            // Step S13b (hair.sim team_parallel bit 1): when a guide fits a wave, the pass is one round a wave of guides and no recurrence on the
            // guide's thread: each lane one constraint's terms (as below), the tridiagonal solved across the guide's lanes (HairTeamCyclicSolve),
            // its upper point's move from its multiplier and the next lane's; the guide's largest strain before the pass from its lanes
            // (HairTeamWaveMax) decides the bound, as on the guide's thread.
            const bool stretchInWave = HAIR_TEAM_PARALLEL_STRETCH && HairTeamWaveFits();
            uint bound = 0u;
            if (stretchInWave)
            {
                const uint steps = HairTeamWaveSteps();
                const uint rounds = HairTeamWaveRounds();
                const uint wave = groupIndex / HAIR_TEAM_WAVE;
                const uint lane = groupIndex % HAIR_TEAM_WAVE;
                for (uint round = 0u; round < rounds; ++round)
                {
                    uint slot;
                    uint j;
                    uint first;
                    const bool listed = HairTeamWaveTask(round, wave, lane, slot, j, first);
                    const uint n = listed ? gsT_Count[slot] : 0u;
                    const bool active = listed && (gsT_Flags[slot] & HAIR_TEAM_STRETCH) != 0u && j + 3u <= n; // constraint j + 1 <= n - 2
                    const uint constraint = j + 1u;
                    const uint base = gsT_Base[slot];
                    const uint2 pins = gsT_Pins[slot];
                    float a = 0.0f;
                    float b = 1.0f;
                    float c = 0.0f;
                    float d = 0.0f;
                    float strain = 0.0f;
                    float3 normal = float3(0.0f, 0.0f, 0.0f);
                    float3 normalAfter = normal;
                    if (active)
                    {
                        const float3 fallback = gsT_Fallback[slot].xyz;
                        const HairGuidePoint lower = guidePoints[base + constraint];
                        const HairGuidePoint upper = guidePoints[base + constraint + 1u];
                        const float3 delta = upper.position - lower.position;
                        const float3 restDelta = upper.rigid - lower.rigid;
                        const bool lowerPinned = constraint == 1u || HairRodBit(pins, constraint);
                        const bool upperPinned = HairRodBit(pins, constraint + 1u);
                        if (!(lowerPinned && upperPinned))
                        {
                            strain = HairRodSegmentStrain(lower.position, upper.position, length(restDelta));
                            InterlockedMax(gsT_Strain[slot], asuint(strain));
                        }
                        normal = HairSafeNormalizeOrRest(delta, restDelta, fallback);
                        float3 normalBefore = float3(0.0f, 0.0f, 0.0f);
                        if (constraint >= 2u)
                        {
                            const HairGuidePoint below = guidePoints[base + constraint - 1u];
                            normalBefore = HairSafeNormalizeOrRest(lower.position - below.position, lower.rigid - below.rigid, fallback);
                        }
                        if (constraint + 2u < n)
                        {
                            const HairGuidePoint above = guidePoints[base + constraint + 2u];
                            normalAfter = HairSafeNormalizeOrRest(above.position - upper.position, above.rigid - upper.rigid, fallback);
                        }
                        const float lowerWeight = lowerPinned ? 0.0f : HairRodSolveWeight(simScratch, base + constraint);
                        const float upperWeight = upperPinned ? 0.0f : HairRodSolveWeight(simScratch, base + constraint + 1u);
                        a = -lowerWeight * dot(normalBefore, normal);
                        b = lowerPinned && upperPinned ? (constraint == 1u ? 1.0f : 2.0f) : lowerWeight + upperWeight + gsT_Material[slot].z;
                        c = -upperWeight * dot(normal, normalAfter);
                        d = length(restDelta) - length(delta);
                    }
                    const float multiplier = HairTeamCyclicSolve(a, b, c, d, lane, steps);
                    const float multiplierAfter = WaveReadLaneAt(multiplier, min(lane + 1u, HAIR_TEAM_WAVE - 1u));
                    const float strainBefore = HairTeamWaveMax(strain, lane, j, first, steps);
                    if (!active)
                    {
                        continue;
                    }
                    // (The last constraint's normal after is zero: its point has no constraint above.)
                    const uint i = constraint + 1u;
                    const float3 move = normal * multiplier - normalAfter * multiplierAfter;
                    if (strainBefore > HAIR_ROD_STRETCH_BOUND_ABOVE) // the bounded path (friction through the solve: HairSimulateRodCS)
                    {
                        const float upperWeight = HairRodBit(pins, i) ? 0.0f : HairRodSolveWeight(simScratch, base + i);
                        simScratch[HairRodScratchSlot(base + i)] = float4(move * upperWeight, 0.0f);
                        if (j == 0u)
                        {
                            InterlockedOr(gsT_Flags[slot], HAIR_TEAM_BOUND);
                        }
                        bound = 1u;
                    }
                    else if ((pins.x | pins.y) != 0u)
                    {
                        guidePoints[base + i].position += move * (HairRodBit(pins, i) ? 0.0f : 1.0f);
                    }
                    else
                    {
                        guidePoints[base + i].position += move;
                    }
                }
            }

            // Stretch (HairSimulate's step 5; one pass): each constraint c = point - 1 worked out at its upper point (its normal, the
            // normals beside it, its row's terms, its strain before the pass: HairSimulate's forward loop has the arithmetic), the
            // tridiagonal recurrences on the guide's thread, then each point's move. A pass that starts above the bound's threshold
            // keeps the moves (first scratch row) and tries shares of them (HairTeamMeasure).
            for (t0 = 0u; t0 < (stretchInWave ? 0u : taskRounds); ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTask(t0, groupIndex, false, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_STRETCH) == 0u)
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const uint n = gsT_Count[slot];
                const uint2 pins = gsT_Pins[slot];
                const float3 fallback = gsT_Fallback[slot].xyz;
                const uint constraint = i - 1u;
                const HairGuidePoint lower = guidePoints[base + constraint];
                const HairGuidePoint upper = guidePoints[base + constraint + 1u];
                const float3 delta = upper.position - lower.position;
                const float3 restDelta = upper.rigid - lower.rigid;
                const bool lowerPinned = constraint == 1u || HairRodBit(pins, constraint);
                const bool upperPinned = HairRodBit(pins, constraint + 1u);
                if (!(lowerPinned && upperPinned))
                {
                    InterlockedMax(gsT_Strain[slot], asuint(HairRodSegmentStrain(lower.position, upper.position, length(restDelta))));
                }
                const float3 normal = HairSafeNormalizeOrRest(delta, restDelta, fallback);
                float3 normalBefore = float3(0.0f, 0.0f, 0.0f);
                if (constraint >= 2u)
                {
                    const HairGuidePoint below = guidePoints[base + constraint - 1u];
                    normalBefore = HairSafeNormalizeOrRest(lower.position - below.position, lower.rigid - below.rigid, fallback);
                }
                float3 normalAfter = float3(0.0f, 0.0f, 0.0f);
                if (constraint + 2u < n)
                {
                    const HairGuidePoint above = guidePoints[base + constraint + 2u];
                    normalAfter = HairSafeNormalizeOrRest(above.position - upper.position, above.rigid - upper.rigid, fallback);
                }
                const float lowerWeight = lowerPinned ? 0.0f : HairRodSolveWeight(simScratch, base + constraint);
                const float upperWeight = upperPinned ? 0.0f : HairRodSolveWeight(simScratch, base + constraint + 1u);
                const float offDiagonal = -lowerWeight * dot(normalBefore, normal);
                const uint row = HairRodScratchSlot(base + i);
                simScratch[row + 3u] = float4(offDiagonal, lowerWeight + upperWeight + gsT_Material[slot].z, length(restDelta) - length(delta), dot(normal, normalAfter));
                simScratch[row + 4u] = float4(0.0f, normal);
            }
            if (!stretchInWave)
            {
                AllMemoryBarrierWithGroupSync();
            }
            if (stretching && !stretchInWave)
            {
                // The forward elimination and the multipliers from the tip (HairSimulate's loops, on the terms above).
                const uint base = t_base;
                const uint pointCount = t_pointCount;
                const uint2 pins = gsT_Pins[slotMine];
                float pivotBefore = 1.0f;
                float solvedBefore = 0.0f;
                uint constraint;
                uint j;
                for (uint first = 1u; first + 1u < pointCount; first += HAIR_TEAM_BATCH)
                {
                    float4 batch[HAIR_TEAM_BATCH]; // (step S13a: a batch's terms read together, HAIR_TEAM_BATCH)
                    [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
                    {
                        batch[j] = simScratch[HairRodScratchSlot(base + min(first + j + 1u, pointCount - 1u)) + 3u];
                    }
                    [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
                    {
                        constraint = first + j;
                        if (constraint + 1u < pointCount)
                        {
                            const float4 terms = batch[j];
                            const bool lowerFree = !(constraint == 1u || HairRodBit(pins, constraint));
                            const bool upperFree = !HairRodBit(pins, constraint + 1u);
                            float pivot = terms.y - terms.x * terms.x / pivotBefore;
                            if (!lowerFree && !upperFree)
                            {
                                pivot = constraint == 1u ? 1.0f : 2.0f;
                            }
                            const float solved = (terms.z - terms.x * solvedBefore) / pivot;
                            guidePoints[base + constraint + 1u].scratch0 = pivot;
                            guidePoints[base + constraint + 1u].scratch1 = solved;
                            pivotBefore = pivot;
                            solvedBefore = solved;
                        }
                    }
                }
                const float strainBefore = asfloat(gsT_Strain[slotMine]);
                const bool boundedPass = strainBefore > HAIR_ROD_STRETCH_BOUND_ABOVE; // (friction through the solve: HairSimulateRodCS)
                float multiplierAfter = 0.0f;
                for (uint top = pointCount - 2u; top >= 1u; top = top > HAIR_TEAM_BATCH ? top - HAIR_TEAM_BATCH : 0u)
                {
                    float3 batch[HAIR_TEAM_BATCH]; // pivot, solved, coupling to the constraint after
                    [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
                    {
                        const uint at = base + (top > j ? top - j : 1u) + 1u;
                        batch[j] = float3(guidePoints[at].scratch0, guidePoints[at].scratch1, simScratch[HairRodScratchSlot(at) + 3u].w);
                    }
                    [unroll] for (j = 0u; j < HAIR_TEAM_BATCH; ++j)
                    {
                        constraint = top - j;
                        if (top > j)
                        {
                            const uint row = HairRodScratchSlot(base + constraint + 1u);
                            const float upperWeight = HairRodBit(pins, constraint + 1u) ? 0.0f : 1.0f;
                            const float multiplier = batch[j].y + upperWeight * batch[j].z * multiplierAfter / batch[j].x;
                            simScratch[row + 4u].x = multiplier;
                            multiplierAfter = multiplier;
                        }
                    }
                }
                if (boundedPass)
                {
                    ++t_workSweeps; // the moves applied
                    gsT_Flags[slotMine] |= HAIR_TEAM_BOUND;
                    bound = 1u;
                }
            }
            bound = HairTeamAny(bound, groupIndex);
            if (stretchInWave && stretching && (gsT_Flags[slotMine] & HAIR_TEAM_BOUND) != 0u)
            {
                ++t_workSweeps; // the moves applied
            }
            // Each point's move: the direct path, or kept for the bound.
            for (t0 = 0u; t0 < (stretchInWave ? 0u : taskRounds); ++t0)
            {
                uint slot;
                uint i;
                if (!HairTeamTask(t0, groupIndex, false, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_STRETCH) == 0u)
                {
                    continue;
                }
                const uint base = gsT_Base[slot];
                const uint n = gsT_Count[slot];
                const uint2 pins = gsT_Pins[slot];
                const float4 own = simScratch[HairRodScratchSlot(base + i) + 4u];
                const float4 after = i + 1u < n ? simScratch[HairRodScratchSlot(base + i + 1u) + 4u] : float4(0.0f, 0.0f, 0.0f, 0.0f);
                const bool pinnedGuide = (pins.x | pins.y) != 0u;
                if ((gsT_Flags[slot] & HAIR_TEAM_BOUND) != 0u)
                {
                    const float upperWeight = HairRodBit(pins, i) ? 0.0f : HairRodSolveWeight(simScratch, base + i);
                    simScratch[HairRodScratchSlot(base + i)] = float4((own.yzw * own.x - after.yzw * after.x) * upperWeight, 0.0f);
                }
                else if (pinnedGuide)
                {
                    const float upperWeight = HairRodBit(pins, i) ? 0.0f : 1.0f;
                    guidePoints[base + i].position += (own.yzw * own.x - after.yzw * after.x) * upperWeight;
                }
                else
                {
                    guidePoints[base + i].position += own.yzw * own.x - after.yzw * after.x;
                }
            }
            if (bound != 0u)
            {
                // Step S4d's bound: the largest strain with `trial` of the moves taken, from all of them by halves; the first share that does not
                // raise it, or none (HairSimulate's loop, its measure spread over the threads).
                float share = 1.0f;
                float trial = 1.0f;
                bool raised = false;
                uint attempt = 0u;
                bool trying = stretching && (gsT_Flags[slotMine] & HAIR_TEAM_BOUND) != 0u;
                const float strainBefore = trying ? asfloat(gsT_Strain[slotMine]) : 0.0f;
                for (;;)
                {
                    if (trying)
                    {
                        gsT_Flags[slotMine] |= HAIR_TEAM_MEASURE | HAIR_TEAM_TRIAL;
                        gsT_Trial[slotMine] = trial;
                        gsT_Strain[slotMine] = 0u;
                        ++t_workBound;
                    }
                    else if (groupIndex < HAIR_TEAM_GUIDES)
                    {
                        gsT_Flags[slotMine] &= ~(HAIR_TEAM_MEASURE | HAIR_TEAM_TRIAL);
                    }
                    if (HairTeamAny(trying ? 1u : 0u, groupIndex) == 0u)
                    {
                        break;
                    }
                    HairTeamMeasure(taskRounds, groupIndex, guidePoints, simScratch);
                    if (trying)
                    {
                        const float strainAfter = asfloat(gsT_Strain[slotMine]);
                        if (attempt == 0u)
                        {
                            raised = strainBefore > HAIR_ROD_STRETCH_BOUND_ABOVE && strainAfter > strainBefore;
                            if (!raised)
                            {
                                trying = false;
                            }
                            share = 0.0f;
                        }
                        else if (strainAfter <= strainBefore)
                        {
                            share = trial;
                            trying = false;
                        }
                        trial *= 0.5f;
                        ++attempt;
                        trying = trying && attempt <= HAIR_ROD_STRETCH_BOUND_HALVINGS;
                    }
                }
                if (stretching && (gsT_Flags[slotMine] & HAIR_TEAM_BOUND) != 0u)
                {
                    share = raised ? share : 1.0f;
                    if (raised)
                    {
                        ++t_stretchRaised;
                        if (share > 0.0f)
                        {
                            ++t_stretchShortened;
                        }
                        else
                        {
                            ++t_stretchDiscarded;
                        }
                    }
                    gsT_Trial[slotMine] = share;
                    gsT_Flags[slotMine] &= ~(HAIR_TEAM_MEASURE | HAIR_TEAM_TRIAL);
                }
                AllMemoryBarrierWithGroupSync();
                for (t0 = 0u; t0 < taskRounds; ++t0)
                {
                    uint slot;
                    uint i;
                    if (!HairTeamTask(t0, groupIndex, false, slot, i) || i < 2u || (gsT_Flags[slot] & HAIR_TEAM_BOUND) == 0u)
                    {
                        continue;
                    }
                    const uint base = gsT_Base[slot];
                    guidePoints[base + i].position += simScratch[HairRodScratchSlot(base + i)].xyz * gsT_Trial[slot];
                }
            }
            // Step S10a: after the usual passes, another while the largest |strain| is above the tolerance and improving.
            const bool extra = stretching && t_guarded && !t_guardFutile && pass + 1u >= HAIR_STRETCH_PASSES;
            if (stretching)
            {
                gsT_Flags[slotMine] = (gsT_Flags[slotMine] & ~(HAIR_TEAM_STRETCH | HAIR_TEAM_BOUND | HAIR_TEAM_TRIAL | HAIR_TEAM_MEASURE)) |
                    (extra ? HAIR_TEAM_MEASURE : 0u);
                gsT_Strain[slotMine] = 0u;
            }
            if (HairTeamAny(extra ? 1u : 0u, groupIndex) != 0u)
            {
                HairTeamMeasure(taskRounds, groupIndex, guidePoints, simScratch);
            }
            if (extra)
            {
                const float next = asfloat(gsT_Strain[slotMine]);
                ++t_workSweeps;
                const bool progress = pass + 1u == HAIR_STRETCH_PASSES || next < guardWorst * HAIR_ROD_GUARD_PROGRESS;
                guardWorst = next;
                if (progress && next > HAIR_ROD_GUARD_TOLERANCE && pass + 1u < HAIR_STRETCH_PASSES + HAIR_ROD_GUARD_EXTRA_PASSES)
                {
                    lastPass = pass + 2u;
                    ++t_guardExtraPasses;
                }
                gsT_Flags[slotMine] &= ~HAIR_TEAM_MEASURE;
            }
            if (stretching)
            {
                gsT_LastPass[slotMine] = lastPass;
            }
        }

}

// The part's end: the substep-end strain, the guard's retry, the frames' update (7r), the next part.
void HairSplitPartEnd(uint3 groupId, uint groupIndex)
{
    HAIR_SPLIT_PREAMBLE;
    const bool running = guideThread && t_running != 0u;
    const bool stepping = guideThread && t_stepping != 0u;
    const bool cooperative = gsT_ListCount <= HAIR_TEAM_COOPERATIVE;
    const uint taskRounds = (gsT_ListCount * gsT_Stride + HAIR_TEAM_THREADS - 1u) / HAIR_TEAM_THREADS;
    const float frameShare = gsT_Part[slotSafe].x;
    const uint tickEnd = guideThread ? t_tickEnd : 0u;
    const HairQuat substepRoot = HairQuatMake(gsT_Root[slotSafe].xyz, gsT_Root[slotSafe].w);
        // The part's end: the substep-end strain (by the threads), then on the guide's thread the guard's retry, the frames' update, the next
        // part.
        if (stepping)
        {
            gsT_Flags[slotMine] = (gsT_Flags[slotMine] & ~(HAIR_TEAM_TRIAL | HAIR_TEAM_BOUND | HAIR_TEAM_STRETCH)) | HAIR_TEAM_MEASURE;
            gsT_Strain[slotMine] = 0u;
        }
        if (HairTeamAny(stepping ? 1u : 0u, groupIndex) != 0u)
        {
            HairTeamMeasure(taskRounds, groupIndex, guidePoints, simScratch);
        }
        bool framing = false;
        if (stepping)
        {
            gsT_Flags[slotMine] &= ~HAIR_TEAM_MEASURE;
            HairTeamColliderShift(slotMine);
            bool retry = false;
            const float endStrain = asfloat(gsT_Strain[slotMine]);
            ++t_workSweeps;
            if (t_guarded && endStrain > HAIR_ROD_GUARD_TOLERANCE)
            {
                if (!t_guardFutile)
                {
                    const float partTravel = t_colliderTravel * ((float)t_ticks / (float)t_tickTotal);
                    t_guardFutile = HairRodGuardStartedInside(simScratch, t_base, gsT_Mask[slotMine], frameShare, HAIR_ROD_GUARD_INSIDE + partTravel);
                    if (!t_guardFutile && HairRodGuardStartedSqueezed(simScratch, t_base, t_pointCount, gsT_Pins[slotMine], gsT_Mask[slotMine], frameShare,
                            gsT_Fallback[slotMine].w, HAIR_ROD_GUARD_SQUEEZE_BAND + partTravel))
                    {
                        t_guardFutile = true;
                        t_guardSqueezed = true;
                    }
                }
                if (t_ticks > 1u && HairRodGuardMayHalve(t_guardSplits + t_guardRetries, t_guardFutile, t_askedSubsteps))
                {
                    HairRodGuardRestore(guidePoints, guideFrames, simScratch, t_base, t_pointCount);
                    ++t_workSweeps;
                    t_slide = t_slideSaved;
                    t_airTakenSteps = t_airTakenSaved;
                    t_ticks /= 2u;
                    ++t_guardRetries;
                    retry = true;
                }
                else
                {
                    ++t_guardCapped;
                }
            }
            if (!retry)
            {
                t_substepStrainMax = max(t_substepStrainMax, endStrain);
                framing = true;
            }
        }

        // 7r. The frames: exact Newton steps with a line search until no frame turns by more than HAIR_ROD_TWIST_TOLERANCE, at most
        //     HAIR_ROD_TWIST_ITERATIONS (HairTeamFramesStep).
        const bool framed = framing;
        float turned = 1.0f;
        uint energy = t_workEnergy;
        // (Step S13b: with team_parallel's in-wave frames step every part takes it, whatever its guides.)
        const bool framesInWave = HAIR_TEAM_PARALLEL_FRAMES && HairTeamWaveFits();
        if (!cooperative && !framesInWave && framing)
        {
            for (uint iteration = 0u; iteration < HAIR_ROD_TWIST_ITERATIONS; ++iteration)
            {
                turned = HairRodUpdateFrames(guidePoints, guideFrames, rodRests, guideRest, t_restBase, t_base, t_restBase, t_pointCount, substepRoot,
                    HairTeamSolveParameters(slotMine), gsT_Fallback[slotMine].xyz, true, gsT_Pins[slotMine], energy);
                ++t_twistIterations;
                t_workSweeps += 2u;
                if (turned <= (framesSettle ? HAIR_ROD_TWIST_SETTLE : HAIR_ROD_TWIST_TOLERANCE))
                {
                    break;
                }
            }
            framing = false;
        }
        for (uint iteration = 0u; cooperative || framesInWave; ++iteration)
        {
            if (groupIndex < HAIR_TEAM_GUIDES)
            {
                gsT_Flags[slotMine] = framing ? gsT_Flags[slotMine] | HAIR_TEAM_FRAMES : gsT_Flags[slotMine] & ~(HAIR_TEAM_FRAMES | HAIR_TEAM_SEARCH);
                gsT_Trial[slotMine] = 1.0f;
            }
            if (HairTeamAny(framing ? 1u : 0u, groupIndex) == 0u)
            {
                break;
            }
            const float step = HairTeamFramesStep(taskRounds, groupIndex, framing, energy, guidePoints, guideFrames, simScratch, rodRests, guideRest);
            if (framing)
            {
                turned = step;
                ++t_twistIterations;
                t_workSweeps += 2u;
                framing = turned > (framesSettle ? HAIR_ROD_TWIST_SETTLE : HAIR_ROD_TWIST_TOLERANCE) && iteration + 1u < HAIR_ROD_TWIST_ITERATIONS;
            }
        }
        if (framed)
        {
            t_workEnergy = energy;
            t_twistResidual = max(t_twistResidual, turned);
            if (t_guarded)
            {
                t_tick = tickEnd;
                t_ticks = HairRodGuardNextTicks(t_tick);
                ++t_guardSubsteps;
            }
        }
        if (running)
        {
            ++t_substep;
        }
        AllMemoryBarrierWithGroupSync();
}

#include "HairShaders/hairSimulateSplitKernels.hlsli"

#endif // HAIR_SIMULATE_SPLIT_HLSLI
