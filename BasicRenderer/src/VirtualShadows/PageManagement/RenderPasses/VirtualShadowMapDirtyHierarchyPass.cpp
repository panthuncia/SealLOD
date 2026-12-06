#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapDirtyHierarchyPass.h"
#include "Render/PassBuilders.h"

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <VSM/VsmLayout.h>
#include <VSM/VsmRootConstants.h>
#include <VSM/VsmSettingNames.h>
#include <VSM/VsmNames.h>
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "../shaders/PerPassRootConstants/clodVirtualShadowDirtyHierarchyRootConstants.h"

VirtualShadowMapDirtyHierarchyPass::VirtualShadowMapDirtyHierarchyPass(
    vsm::Services services,
    std::shared_ptr<vsm::State> state,
    std::shared_ptr<org::PixelBuffer> pageTableTexture,
    std::shared_ptr<org::PixelBuffer> dirtyHierarchyTexture,
    std::shared_ptr<org::Buffer> clipmapInfoBuffer)
    : m_services(services)
    , m_state(std::move(state))
    , m_pageTableTexture(std::move(pageTableTexture))
    , m_dirtyHierarchyTexture(std::move(dirtyHierarchyTexture))
    , m_clipmapInfoBuffer(std::move(clipmapInfoBuffer))
{
}

VirtualShadowMapDirtyHierarchyBindings VirtualShadowMapDirtyHierarchyPass::Declare(org::PassBuilder& builder)
{
    builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    builder.ConstantBuffer(VsmIn::View::FrameConstants);
    std::vector<org::UavView> mipViews;
    for (uint32_t mip = 0; mip < m_dirtyHierarchyTexture->GetMipLevels(); ++mip)
        mipViews.push_back({static_cast<uint32_t>(org::UAVViewType::Texture2DArrayFull), mip});
    auto hierarchy = builder.UnorderedAccess(Subresources(m_dirtyHierarchyTexture, org::FromMip{0}), std::span<const org::UavView>{mipViews});
    return {
        m_services.Pipelines().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/VirtualShadows/vsmPageManagement.hlsl",
            L"CLodVirtualShadowBuildDirtyHierarchyCSMain", "CLod.VirtualShadow.DirtyHierarchy.PSO")),
        builder.ShaderResource(Subresources(m_pageTableTexture, org::Mip{0, 1}), {static_cast<uint32_t>(org::SRVViewType::Texture2DArrayFull)}),
        std::move(hierarchy.views),
        builder.ShaderResource(m_clipmapInfoBuffer)};
}

VirtualShadowMapDirtyHierarchyFrame VirtualShadowMapDirtyHierarchyPass::Prepare(
    const VirtualShadowMapDirtyHierarchyBindings&, const org::PassPrepareContext&) const {
    return {vsm::ResolveResolutionConfig(vsm::ReadResolutionSettings(m_services)).pageTableResolution,
        CLodVirtualShadowActiveSliceCount(m_state->Counters().activeLocalFaceCount.load(std::memory_order_relaxed))};
}

void VirtualShadowMapDirtyHierarchyPass::Record(const VirtualShadowMapDirtyHierarchyBindings& bindings,
    const VirtualShadowMapDirtyHierarchyFrame& frame, org::PassRecordContext& recording) {
    const uint32_t mipCount = static_cast<uint32_t>(bindings.hierarchy.size());
    if (mipCount == 0) return;
    recording.BindComputePipeline(bindings.pipeline);
    const uint32_t sliceCount = frame.activeSliceCount;
    for (uint32_t mip = 0; mip < mipCount; ++mip) {
        const bool pageTable = mip == 0; const uint32_t src = pageTable ? frame.pageTableResolution : (std::max)(frame.pageTableResolution >> (mip - 1u), 1u);
        const uint32_t dst = pageTable ? src : (src > 1u ? src >> 1u : 1u);
        if (!pageTable) recording.UavBarrier();
        org::modules::record::MiscConstants constants{};
        constants[CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_DESCRIPTOR_INDEX] = pageTable
            ? recording.Index(bindings.pageTable)
            : recording.Index(bindings.hierarchy[mip - 1u]);
        constants[CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_DEST_DESCRIPTOR_INDEX] = recording.Index(bindings.hierarchy[mip]);
        constants[CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_IS_PAGE_TABLE] = pageTable ? 1u : 0u;
        constants[CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_SOURCE_RESOLUTION] = src;
        constants[CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_CLIPMAP_COUNT] = sliceCount;
        constants[CLOD_VIRTUAL_SHADOW_DIRTY_HIERARCHY_CLIPMAP_INFO_DESCRIPTOR_INDEX] = recording.Index(bindings.clipmapInfo);
        org::modules::record::PushMiscConstants(recording, constants);
        const uint32_t groups = (dst + 7u) / 8u;
        recording.Commands().Dispatch(groups, groups, sliceCount);
    }
}
