#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapClearDirtyBitsPass.h"
#include "Render/PassBuilders.h"

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <VSM/VsmLayout.h>
#include <VSM/VsmRootConstants.h>
#include <VSM/VsmSettingNames.h>
#include <VSM/VsmNames.h>
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

#include "../shaders/PerPassRootConstants/clodVirtualShadowClearDirtyBitsRootConstants.h"

VirtualShadowMapClearDirtyBitsPass::VirtualShadowMapClearDirtyBitsPass(
    vsm::Services services,
    std::shared_ptr<vsm::State> state,
    std::shared_ptr<org::PixelBuffer> pageTableTexture,
    std::shared_ptr<org::Buffer> allocationRequestsBuffer,
    std::shared_ptr<org::Buffer> allocationCountBuffer,
    std::shared_ptr<org::Buffer> indirectArgsBuffer,
    std::shared_ptr<org::Buffer> dirtyFlagsBuffer,
    std::shared_ptr<org::Buffer> statsBuffer)
    : m_services(services)
    , m_state(std::move(state))
    , m_pageTableTexture(std::move(pageTableTexture))
    , m_dirtyFlagsBuffer(std::move(dirtyFlagsBuffer))
    , m_statsBuffer(std::move(statsBuffer))
{
    (void)allocationRequestsBuffer;
    (void)allocationCountBuffer;
    (void)indirectArgsBuffer;
}

VirtualShadowMapClearDirtyBitsBindings VirtualShadowMapClearDirtyBitsPass::Declare(org::PassBuilder& builder)
{
    builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    builder.ConstantBuffer(VsmIn::View::FrameConstants);
    return {
        m_services.Pipelines().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/VirtualShadows/vsmPageManagement.hlsl",
            L"CLodVirtualShadowClearDirtyBitsCSMain", "CLod.VirtualShadow.ClearDirtyBits.PSO")),
        builder.UnorderedAccess(m_pageTableTexture, {static_cast<uint32_t>(org::UAVViewType::Texture2DArrayFull)}),
        builder.UnorderedAccess(m_dirtyFlagsBuffer),
        builder.UnorderedAccess(m_statsBuffer)};
}

void VirtualShadowMapClearDirtyBitsPass::Initialize()
{
}

VirtualShadowMapClearDirtyBitsFrame VirtualShadowMapClearDirtyBitsPass::Prepare(
    const VirtualShadowMapClearDirtyBitsBindings&, const org::PassPrepareContext&) const {
    return {vsm::ResolveResolutionConfig(vsm::ReadResolutionSettings(m_services)).pageTableResolution,
        CLodVirtualShadowActiveSliceCount(m_state->Counters().activeLocalFaceCount.load(std::memory_order_relaxed))};
}

void VirtualShadowMapClearDirtyBitsPass::ShutdownPass()
{
}

void VirtualShadowMapClearDirtyBitsPass::Record(const VirtualShadowMapClearDirtyBitsBindings& bindings,
    const VirtualShadowMapClearDirtyBitsFrame& frame, org::PassRecordContext& recording) {
    org::modules::record::MiscConstants constants{};
    constants[CLOD_VIRTUAL_SHADOW_CLEAR_DIRTY_BITS_PAGE_TABLE_DESCRIPTOR_INDEX] = recording.Index(bindings.pageTable);
    constants[CLOD_VIRTUAL_SHADOW_CLEAR_DIRTY_BITS_PAGE_TABLE_RESOLUTION] = frame.pageTableResolution;
    constants[CLOD_VIRTUAL_SHADOW_CLEAR_DIRTY_BITS_STATS_DESCRIPTOR_INDEX] = recording.Index(bindings.stats);
    constants[CLOD_VIRTUAL_SHADOW_CLEAR_DIRTY_BITS_DIRTY_FLAGS_DESCRIPTOR_INDEX] = recording.Index(bindings.dirtyFlags);
    const uint32_t groups = (frame.pageTableResolution + 7u) / 8u;
    org::modules::record::DispatchCompute(recording, bindings.pipeline, constants, groups, groups, frame.activeSliceCount);
}
