#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapComposePagesPass.h"
#include "Render/PassBuilders.h"

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "../shaders/PerPassRootConstants/clodVirtualShadowComposeRootConstants.h"

VirtualShadowMapComposePagesPass::VirtualShadowMapComposePagesPass(
    vsm::Services services,
    std::shared_ptr<org::PixelBuffer> staticPagesTexture,
    std::shared_ptr<org::PixelBuffer> dynamicPagesTexture,
    std::shared_ptr<org::PixelBuffer> pageTableTexture,
    std::shared_ptr<org::Buffer> pageMetadataBuffer,
    std::shared_ptr<org::Buffer> statsBuffer)
    : m_services(services)
    , m_staticPagesTexture(std::move(staticPagesTexture))
    , m_dynamicPagesTexture(std::move(dynamicPagesTexture))
    , m_pageTableTexture(std::move(pageTableTexture))
    , m_pageMetadataBuffer(std::move(pageMetadataBuffer))
    , m_statsBuffer(std::move(statsBuffer))
{
}

VirtualShadowMapComposePagesBindings VirtualShadowMapComposePagesPass::Declare(org::PassBuilder& builder)
{
    builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    return {m_services.Pipelines().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/VirtualShadows/vsmPageManagement.hlsl",
                L"CLodVirtualShadowComposePhysicalPagesCSMain", "CLod.VirtualShadow.ComposePhysicalPages.PSO",
                {{L"CLOD_VSM_TWO_LAYER_COMPOSE_VERSION", L"2"}})),
        builder.ShaderResource(m_staticPagesTexture), builder.UnorderedAccess(m_dynamicPagesTexture),
        builder.ShaderResource(m_pageTableTexture, {static_cast<uint32_t>(org::SRVViewType::Texture2DArrayFull)}), builder.ShaderResource(m_pageMetadataBuffer),
        builder.UnorderedAccess(m_statsBuffer)};
}

VirtualShadowMapComposePagesFrame VirtualShadowMapComposePagesPass::Prepare(
    const VirtualShadowMapComposePagesBindings&, const org::PassPrepareContext&) const {
    const auto config = vsm::ResolveResolutionConfig(vsm::ReadResolutionSettings(m_services));
    return {config.pageTableResolution, config.maxPhysicalPages, config.physicalAtlasPagesWide};
}

void VirtualShadowMapComposePagesPass::Record(const VirtualShadowMapComposePagesBindings& bindings,
    const VirtualShadowMapComposePagesFrame& frame, org::PassRecordContext& recording) {
    org::modules::record::MiscConstants constants{};
    constants[CLOD_VIRTUAL_SHADOW_COMPOSE_STATIC_PAGES_DESCRIPTOR_INDEX] = recording.Index(bindings.staticPages);
    constants[CLOD_VIRTUAL_SHADOW_COMPOSE_DYNAMIC_PAGES_DESCRIPTOR_INDEX] = recording.Index(bindings.dynamicPages);
    constants[CLOD_VIRTUAL_SHADOW_COMPOSE_PAGE_TABLE_DESCRIPTOR_INDEX] = recording.Index(bindings.pageTable);
    constants[CLOD_VIRTUAL_SHADOW_COMPOSE_PAGE_METADATA_DESCRIPTOR_INDEX] = recording.Index(bindings.pageMetadata);
    constants[CLOD_VIRTUAL_SHADOW_COMPOSE_PAGE_TABLE_RESOLUTION] = frame.pageTableResolution;
    constants[CLOD_VIRTUAL_SHADOW_COMPOSE_PHYSICAL_PAGE_COUNT] = frame.maxPhysicalPages;
    constants[CLOD_VIRTUAL_SHADOW_COMPOSE_PHYSICAL_ATLAS_PAGES_WIDE] = frame.physicalAtlasPagesWide;
    constants[CLOD_VIRTUAL_SHADOW_COMPOSE_STATS_DESCRIPTOR_INDEX] = recording.Index(bindings.stats);
    org::modules::record::DispatchCompute(recording, bindings.pipeline, constants, frame.maxPhysicalPages);
}
