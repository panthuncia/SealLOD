// CLod's shadow writer kernels: the pages under moved instances invalidated, and its completion reported to the virtual
// shadow map (VirtualShadows/CLodWriter).
#include "PerPassRootConstants/clodVirtualShadowReportCompletionRootConstants.h"
#include "PerPassRootConstants/clodVirtualShadowInvalidateRootConstants.h"
#include "host/clod_scene.hlsli"
#include "include/vsm/vsmPageManagement.hlsli"
// CLod's writer is still on the names before the VSM library.
#include "include/clodVirtualShadowClipmap.hlsli"
#include "include/clodVirtualShadowDepth.hlsli"
#include "include/waveIntrinsicsHelpers.hlsli"

// The CLod writer's part of the above: no culling queue or buffer dropped a record and no Reyes queue overflowed. Runs once,
// after CLod's last shadow raster pass; sets the VSM's writers-incomplete flag when CLod's shadow work did not all run.
[shader("compute")]
[numthreads(1, 1, 1)]
void CLodVirtualShadowReportWriterCompletionCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    StructuredBuffer<CLodReplayBufferState> replayState =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_REPORT_COMPLETION_REPLAY_STATE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> writersIncomplete =
        ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_REPORT_COMPLETION_WRITERS_INCOMPLETE_DESCRIPTOR_INDEX];
    const CLodReplayBufferState replay = replayState[0];
    const bool complete = replay.nodeDropped == 0u &&
        replay.meshletDropped == 0u &&
        replay.reyesSplitDropped == 0u &&
        replay.reyesDiceDropped == 0u &&
        replay.shadowWorkDropped == 0u &&
        CLodVirtualShadowLoadOptionalCounter(CLOD_VIRTUAL_SHADOW_REPORT_COMPLETION_REYES_SPLIT_OVERFLOW_A_DESCRIPTOR_INDEX) == 0u &&
        CLodVirtualShadowLoadOptionalCounter(CLOD_VIRTUAL_SHADOW_REPORT_COMPLETION_REYES_SPLIT_OVERFLOW_B_DESCRIPTOR_INDEX) == 0u &&
        CLodVirtualShadowLoadOptionalCounter(CLOD_VIRTUAL_SHADOW_REPORT_COMPLETION_REYES_DICE_OVERFLOW_DESCRIPTOR_INDEX) == 0u;
    if (!complete) {
        writersIncomplete[0] = 1u;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CLodVirtualShadowInvalidatePagesCSMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    ConstantBuffer<ClodFrameConstants> perFrameBuffer = ClodHostFrameConstants();
    StructuredBuffer<CLodVirtualShadowCompactShadowCameraInfo>
        compactShadowCameraBuffer =
            ResourceDescriptorHeap[ResourceDescriptorIndex(
                Vsm::CompactShadowCameras)];
    StructuredBuffer<CLodVirtualShadowInvalidationInput> invalidationInputs = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_INPUTS_DESCRIPTOR_INDEX];
    StructuredBuffer<uint> invalidationCountBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_INPUT_COUNT_DESCRIPTOR_INDEX];
    StructuredBuffer<CLodVirtualShadowClipmapInfo> clipmapInfos = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_CLIPMAP_INFO_DESCRIPTOR_INDEX];
    RWTexture2DArray<uint> pageTable = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_TABLE_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint> dirtyFlags = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_DIRTY_FLAGS_DESCRIPTOR_INDEX];
    RWStructuredBuffer<uint4> pageMetadata = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_METADATA_DESCRIPTOR_INDEX];
    RWStructuredBuffer<float4> directionalPageViewInfo = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_PAGE_VIEW_INFO_DESCRIPTOR_INDEX];
    RWStructuredBuffer<CLodVirtualShadowStats> statsBuffer = ResourceDescriptorHeap[CLOD_VIRTUAL_SHADOW_INVALIDATE_STATS_DESCRIPTOR_INDEX];

    const uint inputIndex = dispatchThreadId.x;
    const uint inputCount = invalidationCountBuffer.Load(0);
    if (inputIndex >= inputCount)
    {
        return;
    }

    const CLodVirtualShadowInvalidationInput input = invalidationInputs[inputIndex];
    const ClodMeshTemplate instanceData = ClodHostLoadMeshTemplateForDraw(input.perMeshInstanceBufferIndex);
    const ClodInstanceTransform objectData = ClodHostLoadInstanceTransformForDraw(input.perMeshInstanceBufferIndex);
    const float baseRadius = instanceData.boundingSphere.sphere.w;
    const uint clipmapCount = min(CLOD_VIRTUAL_SHADOW_INVALIDATE_CLIPMAP_COUNT, kCLodVirtualShadowClipmapCount);

    if ((input.flags & kCLodVirtualShadowInvalidationFlagUseCurrentBounds) != 0u)
    {
        const float currentScale = CLodMaxAxisScale_RowVector(objectData.model);
        const float3 currentCenter = mul(float4(instanceData.boundingSphere.sphere.xyz, 1.0f), objectData.model).xyz;
        CLodInvalidateVirtualShadowSphere(
            currentCenter,
            baseRadius * currentScale,
            clipmapCount,
            input.clipmapMask,
            perFrameBuffer.frameIndex,
            kCLodVirtualShadowInvalidationStatsReasonCurrentBounds,
            compactShadowCameraBuffer,
            clipmapInfos,
            pageTable,
            dirtyFlags,
            pageMetadata,
            directionalPageViewInfo,
            statsBuffer);
    }

    if ((input.flags & kCLodVirtualShadowInvalidationFlagUsePreviousBounds) != 0u)
    {
        const float previousScale = CLodMaxAxisScale_RowVector(objectData.prevModel);
        const float3 previousCenter = mul(float4(instanceData.boundingSphere.sphere.xyz, 1.0f), objectData.prevModel).xyz;
        CLodInvalidateVirtualShadowSphere(
            previousCenter,
            baseRadius * previousScale,
            clipmapCount,
            input.clipmapMask,
            perFrameBuffer.frameIndex,
            kCLodVirtualShadowInvalidationStatsReasonPreviousBounds,
            compactShadowCameraBuffer,
            clipmapInfos,
            pageTable,
            dirtyFlags,
            pageMetadata,
            directionalPageViewInfo,
            statsBuffer);
    }
}
