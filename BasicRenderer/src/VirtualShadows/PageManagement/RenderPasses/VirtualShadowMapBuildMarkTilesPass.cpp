#include "VirtualShadows/PageManagement/RenderPasses/VirtualShadowMapBuildMarkTilesPass.h"
#include "Render/PassBuilders.h"

#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "Render/Runtime/UploadTypes.h"
#include "Resources/Buffers/Buffer.h"
#include "../shaders/PerPassRootConstants/clodVirtualShadowBuildMarkTilesRootConstants.h"

VirtualShadowMapBuildMarkTilesPass::VirtualShadowMapBuildMarkTilesPass(
    vsm::Services services,
    std::shared_ptr<org::Buffer> tileWorkBuffer,
    std::shared_ptr<org::Buffer> tileCountBuffer,
    std::shared_ptr<const vsm::IFrameSource> frameSource)
    : m_services(services)
    , m_tileWorkBuffer(std::move(tileWorkBuffer))
    , m_tileCountBuffer(std::move(tileCountBuffer))
    , m_frameSource(std::move(frameSource))
{
}

VirtualShadowMapBuildMarkTilesBindings VirtualShadowMapBuildMarkTilesPass::Declare(org::PassBuilder& builder)
{
    builder.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    builder.ShaderResource(Subresources(CLodIn::View::PrimaryLinearDepth, org::Mip{ 0, 1 }));
    return {m_services.Pipelines().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/VirtualShadows/vsmPageManagement.hlsl",
                L"CLodVirtualShadowBuildMarkTilesCSMain", "CLod.VirtualShadow.BuildMarkTiles.PSO")),
        builder.UnorderedAccess(m_tileWorkBuffer), builder.UnorderedAccess(m_tileCountBuffer)};
}

void VirtualShadowMapBuildMarkTilesPass::Initialize() {}

void VirtualShadowMapBuildMarkTilesPass::Update(const org::UpdateExecutionContext& executionContext)
{
    (void)executionContext;
    const uint32_t zero = 0u;
    UploadBufferData(&zero, sizeof(uint32_t), org::runtime::UploadTarget::FromShared(m_tileCountBuffer), 0);
}

VirtualShadowMapBuildMarkTilesFrame VirtualShadowMapBuildMarkTilesPass::Prepare(
    const VirtualShadowMapBuildMarkTilesBindings&, const org::PassPrepareContext& preparation) const {
    const vsm::RenderSize size = m_frameSource->ReadRenderSize(preparation.preparationData);
    return {size.width, size.height};
}

void VirtualShadowMapBuildMarkTilesPass::ShutdownPass() {}

void VirtualShadowMapBuildMarkTilesPass::Record(const VirtualShadowMapBuildMarkTilesBindings& bindings,
    const VirtualShadowMapBuildMarkTilesFrame& frame, org::PassRecordContext& recording) {
    org::modules::record::MiscConstants constants{};
    constants[CLOD_VIRTUAL_SHADOW_BUILD_MARK_TILES_TILE_WORK_DESCRIPTOR_INDEX] = recording.Index(bindings.tileWork);
    constants[CLOD_VIRTUAL_SHADOW_BUILD_MARK_TILES_TILE_COUNT_DESCRIPTOR_INDEX] = recording.Index(bindings.tileCount);
    constants[CLOD_VIRTUAL_SHADOW_BUILD_MARK_TILES_SCREEN_WIDTH] = frame.screenWidth;
    constants[CLOD_VIRTUAL_SHADOW_BUILD_MARK_TILES_SCREEN_HEIGHT] = frame.screenHeight;
    constants[CLOD_VIRTUAL_SHADOW_BUILD_MARK_TILES_MAX_TILE_COUNT] = CLodVirtualShadowMaxMarkTileCount;
    org::modules::record::DispatchCompute(recording, bindings.pipeline, constants,
        (frame.screenWidth + CLodVirtualShadowMarkTileSize - 1u) / CLodVirtualShadowMarkTileSize,
        (frame.screenHeight + CLodVirtualShadowMarkTileSize - 1u) / CLodVirtualShadowMarkTileSize);
}
