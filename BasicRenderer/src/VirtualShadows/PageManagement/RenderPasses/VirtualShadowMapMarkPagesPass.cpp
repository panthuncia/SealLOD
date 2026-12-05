#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapMarkPagesPass.h"

#include "Render/PassBuilders.h"

#include <algorithm>
#include <stdexcept>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "Resources/Buffers/Buffer.h"
#include "../shaders/PerPassRootConstants/clodClearUintBufferRootConstants.h"
#include "../shaders/PerPassRootConstants/clodVirtualShadowMarkBlocksRootConstants.h"

VirtualShadowMapMarkPagesPass::VirtualShadowMapMarkPagesPass(
    std::shared_ptr<org::Buffer> tileWorkBuffer,
    std::shared_ptr<org::Buffer> tileCountBuffer,
    std::shared_ptr<org::Buffer> indirectArgsBuffer,
    std::shared_ptr<org::Buffer> markClipmapDataBuffer,
    std::shared_ptr<org::Buffer> markedBlocksMaskBuffer,
    std::shared_ptr<org::Buffer> markedBlocksListBuffer,
    std::shared_ptr<org::Buffer> markedBlocksCountBuffer,
    std::shared_ptr<org::Buffer> receiverSubpageMaskBuffer,
    std::shared_ptr<const vsm::IFrameSource> frameSource)
    : m_frameSource(std::move(frameSource))
    , m_tileWorkBuffer(std::move(tileWorkBuffer))
    , m_tileCountBuffer(std::move(tileCountBuffer))
    , m_indirectArgsBuffer(std::move(indirectArgsBuffer))
    , m_markClipmapDataBuffer(std::move(markClipmapDataBuffer))
    , m_markedBlocksMaskBuffer(std::move(markedBlocksMaskBuffer))
    , m_markedBlocksListBuffer(std::move(markedBlocksListBuffer))
    , m_markedBlocksCountBuffer(std::move(markedBlocksCountBuffer))
    , m_receiverSubpageMaskBuffer(std::move(receiverSubpageMaskBuffer))
{
}

VirtualShadowMapMarkPagesBindings VirtualShadowMapMarkPagesPass::Declare(org::PassBuilder& declaration)
{
    declaration.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    auto* builder = &declaration;
    builder->ShaderResource(CLodVsm::CompactMainCamera);
    // Local light faces' slice rows and cameras.
    builder->ShaderResource(CLodVsm::CompactShadowCameras, CLodVsm::ClipmapInfo);
    org::modules::CommandSignatureDesc signature;
    signature.args = {{.kind = rhi::IndirectArgKind::Dispatch}};
    signature.byteStride = sizeof(CLodReyesDispatchIndirectCommand);
    signature.name = "CLod.VirtualShadow.MarkPages.Signature";
    VirtualShadowMapMarkPagesBindings bindings{
        br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/ClusterLOD/clodUtil.hlsl",
            L"CLodVirtualShadowMarkBlocksCSMain", "CLod.VirtualShadow.MarkPages.PSO")),
        br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/ClusterLOD/clodUtil.hlsl",
            L"ClearUintStructuredBufferCSMain", "CLod.VirtualShadow.MarkBlocks.Clear.PSO")),
        br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/ClusterLOD/clodUtil.hlsl",
            L"ClearUint2StructuredBufferCSMain", "CLod.VirtualShadow.ReceiverMask.ClearUint2.PSO")),
        br::render::CLodPipelineService().DeclareCommandSignature(signature),
        builder->ShaderResource(m_tileWorkBuffer), builder->ShaderResource(m_tileCountBuffer),
        builder->IndirectArguments(m_indirectArgsBuffer), builder->ShaderResource(m_markClipmapDataBuffer),
        builder->UnorderedAccess(m_markedBlocksMaskBuffer), builder->UnorderedAccess(m_markedBlocksListBuffer),
        builder->UnorderedAccess(m_markedBlocksCountBuffer), {}};
    if (m_receiverSubpageMaskBuffer) {
        bindings.receiverMask = builder->UnorderedAccess(m_receiverSubpageMaskBuffer);
    }
    return bindings;
}



void VirtualShadowMapMarkPagesPass::Update(const org::UpdateExecutionContext& executionContext)
{
    (void)executionContext;
    m_activeClipmapCount = (std::min)(
        static_cast<uint32_t>(static_cast<uint8_t>(br::render::CLodTryGetIntSetting("numDirectionalLightCascades").value())),
    CLodVirtualShadowMaxSupportedClipmapCount);
    m_receiverSubpageMode = m_receiverSubpageMaskBuffer
        ? static_cast<uint32_t>(br::render::CLodTryGetIntSetting(CLodDirectionalVirtualShadowReceiverSubpageModeSettingName).value())
        : CLodVirtualShadowReceiverSubpageModeOff;
}

VirtualShadowMarkFrameData VirtualShadowMapMarkPagesPass::Prepare(
    const VirtualShadowMapMarkPagesBindings& bindings, const org::PassPrepareContext& preparation) const
{
    const vsm::RenderSize size = m_frameSource->ReadRenderSize(preparation.preparationData);
    if (m_receiverSubpageMode != CLodVirtualShadowReceiverSubpageModeOff && !bindings.receiverMask)
        throw std::logic_error("receiver subpage mode requires a declared mask");
    return {size.width, size.height, m_activeClipmapCount, m_receiverSubpageMode,
        g_clodVirtualShadowActiveLocalFaceCount.load(std::memory_order_relaxed),
        CLodVirtualShadowActiveSliceCount()};
}

void VirtualShadowMapMarkPagesPass::Record(const VirtualShadowMapMarkPagesBindings& bindings,
    const VirtualShadowMarkFrameData& frame, org::PassRecordContext& recording)
{
    auto& commands = recording.Commands();
    org::modules::record::MiscConstants clearMask{};
    clearMask[CLOD_CLEAR_UINT_BUFFER_DESCRIPTOR_INDEX] = recording.Index(bindings.mask);
    // Only active slices are ever marked.
    const uint32_t markedBlockCount = frame.sliceCount * CLodVirtualShadowMaxBlocksPerClipmap;
    clearMask[CLOD_CLEAR_UINT_BUFFER_COUNT] = markedBlockCount;
    const bool receiver = frame.receiverSubpageMode != CLodVirtualShadowReceiverSubpageModeOff;

    recording.BindComputePipeline(bindings.clearPipeline);
    org::modules::record::PushMiscConstants(recording, clearMask);
    commands.Dispatch((markedBlockCount + 63u) / 64u, 1u, 1u);
    if (receiver) {
        org::modules::record::MiscConstants clearReceiver = clearMask;
        clearReceiver[CLOD_CLEAR_UINT_BUFFER_DESCRIPTOR_INDEX] = recording.Index(*bindings.receiverMask);
        const uint32_t receiverPageCount = frame.sliceCount *
            CLodVirtualShadowMaxPageTableResolution * CLodVirtualShadowMaxPageTableResolution;
        clearReceiver[CLOD_CLEAR_UINT_BUFFER_COUNT] = receiverPageCount;
        recording.BindComputePipeline(frame.receiverSubpageMode == CLodVirtualShadowReceiverSubpageMode8x8
            ? bindings.clearUint2Pipeline : bindings.clearPipeline);
        org::modules::record::PushMiscConstants(recording, clearReceiver);
        commands.Dispatch((receiverPageCount + 63u) / 64u, 1u, 1u);
        recording.BindComputePipeline(bindings.clearPipeline);
    }
    org::modules::record::MiscConstants clearCount = clearMask;
    clearCount[CLOD_CLEAR_UINT_BUFFER_DESCRIPTOR_INDEX] = recording.Index(bindings.count);
    clearCount[CLOD_CLEAR_UINT_BUFFER_COUNT] = 1u;
    org::modules::record::PushMiscConstants(recording, clearCount);
    commands.Dispatch(1u, 1u, 1u);

    constexpr auto uav = rhi::ResourceAccessType::UnorderedAccess;
    if (receiver) recording.BufferBarriers({bindings.mask.Resource(), bindings.count.Resource(), bindings.receiverMask->Resource()}, uav, uav);
    else recording.BufferBarriers({bindings.mask.Resource(), bindings.count.Resource()}, uav, uav);

    org::modules::record::MiscConstants mark{};
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_TILE_WORK_DESCRIPTOR_INDEX] = recording.Index(bindings.tileWork);
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_TILE_COUNT_DESCRIPTOR_INDEX] = recording.Index(bindings.tileCount);
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_SCREEN_WIDTH] = frame.screenWidth;
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_SCREEN_HEIGHT] = frame.screenHeight;
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_ACTIVE_CLIPMAP_COUNT] = frame.activeClipmapCount;
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_CLIPMAP_DATA_DESCRIPTOR_INDEX] = recording.Index(bindings.clipmapData);
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_MASK_DESCRIPTOR_INDEX] = recording.Index(bindings.mask);
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_LIST_DESCRIPTOR_INDEX] = recording.Index(bindings.list);
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_COUNT_DESCRIPTOR_INDEX] = recording.Index(bindings.count);
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_RECEIVER_MASK_DESCRIPTOR_INDEX] = bindings.receiverMask ? recording.Index(*bindings.receiverMask) : 0u;
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_RECEIVER_MASK_ENABLED] = frame.receiverSubpageMode;
    mark[CLOD_VIRTUAL_SHADOW_MARK_BLOCKS_LOCAL_FACE_COUNT] = frame.localFaceCount;
    org::modules::record::DispatchComputeIndirect(recording, bindings.markPipeline, mark, bindings.commandSignature, bindings.indirectArgs);
}
