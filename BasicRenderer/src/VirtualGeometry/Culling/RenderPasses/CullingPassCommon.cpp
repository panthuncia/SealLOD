#include "VirtualGeometry/Culling/RenderPasses/CullingPassCommon.h"
#include "Render/PassBuilders.h"

#include <algorithm>
#include <stdexcept>

#include <tracy/Tracy.hpp>

#include <CLod/Runtime/CLodTelemetry.h>
#include <BasicRenderer/Extensions/Resources/PublishedStateResourceResolver.h>
#include "Render/MemoryIntrospectionAPI.h"
#include "Resources/Buffers/Buffer.h"
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include "BasicRenderer/Pipeline/RenderPhase.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include <CLod/RootConstants/clodWorkGraphRootConstants.h>

namespace br::render {

namespace {

// Debug switch: cull against every virtual shadow page, not just dirty ones.
constexpr bool kDisableVirtualShadowDirtyPageCulling = false;

PublishedResourceQuery ActiveDrawListQuery(const CullingPassConfig& config)
{
    PublishedResourceQuery query{};
    query.owner = PublishedFragmentKind::ActiveDrawLists;
    query.usage = PublishedResourceUsage::ActiveDrawList;
    query.renderPhaseHash = RenderPhase(config.renderPhase.name).hash; // The renderer's phase hash (B4: the query moves off BasicRenderer's published state).
    constexpr std::uint64_t clodBit = 1ull << 63u;
    if (config.clodOnlyWorkloads) query.requiredVariantMask = clodBit;
    else query.forbiddenVariantMask = clodBit;
    return query;
}

}

CullingSettingReaders::CullingSettingReaders(const CullingPassConfig& config)
    : occlusion(CLodBoolSettingGetter("enableOcclusionCulling"))
    , predictiveInvalidation(CLodBoolSettingGetter(CLodDirectionalVirtualShadowPredictiveLodInvalidationSettingName))
    , frustumCulling(CLodBoolSettingGetter(CLodFrustumCullingSettingName))
    , softwareRasterThreshold(CLodIntSettingGetter(config.UsesVirtualShadowOutput()
        ? CLodVirtualShadowSoftwareRasterDiameterThresholdSettingName
        : CLodSoftwareRasterDiameterThresholdSettingName))
    , forcedTraversalDepth(CLodIntSettingGetter(CLodForceTraversalDepthRootSettingName))
    , receiverSubpageMode(CLodIntSettingGetter(CLodDirectionalVirtualShadowReceiverSubpageModeSettingName))
{
}

CullingSettings ReadCullingSettings(const CullingSettingReaders& readers, bool hasReceiverSubpageMask)
{
    CullingSettings result;
    result.telemetry = IsCLodWorkGraphTelemetryEnabled();
    // Every culling pass reads these every frame: by getters made with the pass.
    result.occlusion = readers.occlusion();
    result.predictiveInvalidation = readers.predictiveInvalidation();
    result.frustumCulling = readers.frustumCulling();
    result.softwareRasterThreshold = std::min(static_cast<uint32_t>(readers.softwareRasterThreshold()), 0xFFFFu);
    result.forcedTraversalDepth = static_cast<uint32_t>(readers.forcedTraversalDepth());
    result.receiverSubpageMode = hasReceiverSubpageMask
        ? static_cast<uint32_t>(readers.receiverSubpageMode())
        : CLodVirtualShadowReceiverSubpageModeOff;
    return result;
}

uint32_t BuildCullingFlags(const CullingPassConfig& config, const CullingSettings& settings)
{
    uint32_t flags = 0u;
    if (settings.telemetry) flags |= CLOD_WG_FLAG_TELEMETRY_ENABLED;
    if (config.UsesPerViewDepthOcclusion() && settings.occlusion) flags |= CLOD_WG_FLAG_OCCLUSION_ENABLED;
    if (config.UsesSWClassification()) flags |= CLOD_WG_FLAG_SW_RASTER_ENABLED;
    if (config.softwareRaster == CLodSoftwareRasterMode::Compute) flags |= CLOD_WG_FLAG_COMPUTE_SW_RASTER;
    if (config.UsesVirtualShadowOutput()) {
        if (kDisableVirtualShadowDirtyPageCulling) flags |= CLOD_WG_FLAG_DISABLE_SHADOW_DIRTY_PAGE_CULLING;
        if (settings.predictiveInvalidation) flags |= CLOD_WG_FLAG_VSM_PREDICTIVE_LOD_INVALIDATION;
        if (settings.receiverSubpageMode != CLodVirtualShadowReceiverSubpageModeOff)
            flags |= CLOD_WG_FLAG_VSM_RECEIVER_SUBPAGE_MASK;
    }
    if (!settings.frustumCulling) flags |= CLOD_WG_FLAG_DISABLE_FRUSTUM_CULLING;
    if (config.rayTracingView) {
        flags |= CLOD_WG_FLAG_DISABLE_FRUSTUM_CULLING;
        flags &= ~CLOD_WG_FLAG_OCCLUSION_ENABLED;
    }
    flags |= settings.softwareRasterThreshold << CLOD_WG_SW_RASTER_THRESHOLD_SHIFT;
    if (!config.isFirstPass) flags |= CLOD_WG_FLAG_PHASE2;
    return flags;
}

void DeclareCullingWorkloadInputs(org::RenderPassBuilder& builder, const CullingPassConfig& config)
{
    PublishedResourceQuery visibilityGenerationQuery{};
    visibilityGenerationQuery.owner = PublishedFragmentKind::DrawRecords;
    visibilityGenerationQuery.usage = PublishedResourceUsage::ShaderResource;
    visibilityGenerationQuery.requiredVariantMask = kObjectVisibilityGenerationVariant;
    builder.ShaderResource(PublishedStateResourceResolver(
        PublishedStateSource::ProcessSource(), ActiveDrawListQuery(config)));
    builder.ShaderResource(PublishedStateResourceResolver(
        PublishedStateSource::ProcessSource(), visibilityGenerationQuery));
}

void ResetCullingCounter(const std::shared_ptr<org::Buffer>& counter, const CullingUploader& upload)
{
    const uint32_t zero = 0u;
    upload(&zero, sizeof(zero), counter);
}

void ResetOcclusionReplayState(const std::shared_ptr<org::Buffer>& state, const CullingUploader& upload)
{
    const CLodReplayBufferState replayState{};
    upload(&replayState, sizeof(replayState), state);
}

void ResetCullingTelemetry(const std::shared_ptr<org::Buffer>& telemetry, std::vector<uint32_t>& scratch,
    const CullingUploader& upload)
{
    scratch.assign(CLodWorkGraphTelemetryBufferCount, 0u);
    upload(scratch.data(), scratch.size() * sizeof(uint32_t), telemetry);
}

CullingVoxelQueueTable::CullingVoxelQueueTable(const std::string& stablePassIdentifier, const char* debugName,
    bool enabled)
    : m_id(std::string(CLodVoxelRasterQueueDescriptorBufferId) + "." + stablePassIdentifier)
{
    if (!enabled) return;
    m_buffer = CreateAliasedUnmaterializedStructuredBuffer(1u, sizeof(CLodVoxelRasterQueueDescriptors),
        false, false, false, false);
    m_buffer->SetName(debugName);
    org::memory::SetResourceUsageHint(*m_buffer, "Cluster LOD voxel rasterization");
}

std::wstring CullingVoxelQueueTable::ShaderDefine() const
{
    return L"\"" + std::wstring(m_id.begin(), m_id.end()) + L"\"";
}

void CullingVoxelQueueTable::Upload(const CLodVoxelRasterQueueDescriptors& table, const CullingUploader& upload) const
{
    if (m_buffer) upload(&table, sizeof(table), m_buffer);
}

void CullingVoxelQueueTable::ValidateInterface(const org::PipelineResources& resources, bool expectsTable,
    const char* program) const
{
    const org::ResourceIdentifier id{m_id};
    const bool readsTable = std::ranges::find(resources.mandatoryResourceDescriptorSlots, id)
        != resources.mandatoryResourceDescriptorSlots.end();
    if (readsTable != expectsTable) {
        throw std::runtime_error(std::string("CLod culling shader '") + program
            + "' has an inconsistent voxel-output resource interface (expected="
            + (expectsTable ? "true" : "false") + ", reflected=" + (readsTable ? "true" : "false") + ")");
    }
}

}
