#include "VirtualShadows/Rasterization/RenderPasses/ReyesVirtualShadowRasterizationPass.h"
#include "Render/PassBuilders.h"

#include <string_view>

#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "VirtualGeometry/Integration/CLodHost.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Render/Runtime/UploadTypes.h"
#include "BasicRenderer/Diagnostics/TerrainRvtTelemetry.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "Resources/Buffers/Buffer.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "VirtualGeometry/GraphIntegration/CLodViewTables.h"
#include "../shaders/PerPassRootConstants/clodRasterizationRootConstants.h"
#include "../shaders/PerPassRootConstants/clodReyesPatchRasterRootConstants.h"

ReyesVirtualShadowRasterizationPass::ReyesVirtualShadowRasterizationPass(
    std::shared_ptr<org::Buffer> visibleClustersBuffer,
    std::shared_ptr<org::Buffer> visibleClusterTransformIndicesBuffer,
    std::shared_ptr<org::Buffer> diceQueueBuffer,
    std::shared_ptr<org::Buffer> diceQueueCounterBuffer,
    std::shared_ptr<org::Buffer> rasterWorkBuffer,
    std::shared_ptr<org::Buffer> rasterWorkCounterBuffer,
    std::shared_ptr<org::Buffer> tessTableConfigsBuffer,
    std::shared_ptr<org::Buffer> tessTableVerticesBuffer,
    std::shared_ptr<org::Buffer> tessTableTrianglesBuffer,
    std::shared_ptr<org::Buffer> indirectArgsBuffer,
    std::shared_ptr<org::Buffer> telemetryBuffer,
    std::shared_ptr<org::PixelBuffer> virtualShadowPageTableTexture,
    std::shared_ptr<org::PixelBuffer> virtualShadowPhysicalPagesTexture,
    std::shared_ptr<org::PixelBuffer> virtualShadowDynamicPagesTexture,
    std::shared_ptr<org::Buffer> virtualShadowClipmapInfoBuffer,
    std::shared_ptr<org::ResourceGroup> slabResourceGroup,
    std::string_view resourceName,
    uint32_t phaseIndex)
    : m_visibleClustersBuffer(std::move(visibleClustersBuffer))
    , m_visibleClusterTransformIndicesBuffer(std::move(visibleClusterTransformIndicesBuffer))
    , m_diceQueueBuffer(std::move(diceQueueBuffer))
    , m_diceQueueCounterBuffer(std::move(diceQueueCounterBuffer))
    , m_rasterWorkBuffer(std::move(rasterWorkBuffer))
    , m_rasterWorkCounterBuffer(std::move(rasterWorkCounterBuffer))
    , m_tessTableConfigsBuffer(std::move(tessTableConfigsBuffer))
    , m_tessTableVerticesBuffer(std::move(tessTableVerticesBuffer))
    , m_tessTableTrianglesBuffer(std::move(tessTableTrianglesBuffer))
    , m_indirectArgsBuffer(std::move(indirectArgsBuffer))
    , m_telemetryBuffer(std::move(telemetryBuffer))
    , m_virtualShadowPageTableTexture(std::move(virtualShadowPageTableTexture))
    , m_virtualShadowPhysicalPagesTexture(std::move(virtualShadowPhysicalPagesTexture))
    , m_virtualShadowDynamicPagesTexture(std::move(virtualShadowDynamicPagesTexture))
    , m_virtualShadowClipmapInfoBuffer(std::move(virtualShadowClipmapInfoBuffer))
    , m_slabResourceGroup(std::move(slabResourceGroup))
    , m_phaseIndex(phaseIndex)
{
    m_viewRasterInfoBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(CLodViewRasterInfo), false, false, false, false);
    m_viewRasterInfoBuffer->SetName(std::string(resourceName));
    org::memory::SetResourceUsageHint(*m_viewRasterInfoBuffer, "Cluster LOD Reyes virtual shadow");
}

ReyesVirtualShadowRasterBindings ReyesVirtualShadowRasterizationPass::Declare(org::PassBuilder& declaration)
{
    declaration.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    auto* builder = &declaration;
    builder->ShaderResource(
            CLodIn::Scene::MeshRecords, CLod::MaterialPalettes, CLod::AssemblyMaterialBases,
            CLodIn::Scene::MeshTemplates,
            CLodIn::Scene::DrawRecords,
            CLodIn::Scene::InstanceTransforms,
            CLodIn::Scene::ObjectTransforms,
            CLodIn::View::CullingCameras,
            CLodIn::View::Cameras,
            CLodVsm::DirectionalPageViewInfo,
            CLodIn::Material::MaterialData,
            CLod::Offsets,
            CLod::MeshMetadata,
            CLodIn::Material::OpenPBRData,
            CLodIn::Material::Terrain::Sets,
            CLodIn::Material::Terrain::Layers,
            CLodIn::Material::Terrain::StochasticLayers,
            CLodIn::Material::Terrain::LayerRefs,
            CLodIn::Material::Terrain::Regions,
            CLodIn::Material::Terrain::WeightBlocks,
            CLodIn::Material::Terrain::RvtInfo,
            CLodIn::Material::Terrain::RvtClipInfos,
            CLodIn::Material::Terrain::RvtPageTable,
            CLodIn::Material::Terrain::RvtPageKeys,
            CLodIn::Material::Terrain::RvtPhysicalPageOwner,
            CLodIn::Material::Terrain::RvtPhysicalPageAtlas,
            CLodIn::Material::Terrain::RvtHeightResidentCache,
            CLodIn::Material::Terrain::RvtHeightAtlas,
            CLodIn::Material::Terrain::RvtAlbedoAtlas,
            CLodIn::Material::Terrain::RvtNormalAtlas,
            CLodIn::Material::Terrain::RvtMaterialAtlas,
            CLodIn::Material::TextureStreamingMetadata,
            CLodIn::Deformation::BoneTransforms,
            CLodIn::Deformation::SkinningInstanceInfo);
    builder->UnorderedAccess(
            CLodIn::Material::TextureStreamingFeedback,
            CLodIn::Material::Terrain::RvtRequestMasks,
            CLodIn::Material::Terrain::RvtRequestList,
            CLodIn::Material::Terrain::RvtCounters,
            CLodIn::Material::Terrain::RvtStats);
    builder->ConstantBuffer(CLodIn::View::FrameConstants);

    if (m_slabResourceGroup) {
        builder->ShaderResource(ResourceGroupResolver(m_slabResourceGroup));
    }
    auto defines = IsTerrainRvtTelemetryDebugEnabled()
        ? std::vector<org::modules::PipelineShaderDefine>{ org::modules::PipelineShaderDefine{ L"TERRAIN_RVT_TELEMETRY", L"1" } }
        : std::vector<org::modules::PipelineShaderDefine>{};
    defines.push_back({ L"CLOD_VSM_TWO_LAYER_REYES_VERSION", L"2" });
    org::modules::CommandSignatureDesc signature;
    signature.args = {{.kind = rhi::IndirectArgKind::Dispatch}};
    signature.byteStride = sizeof(CLodReyesDispatchIndirectCommand);
    signature.name = "CLod.ReyesPatchVirtualShadowRaster.Signature";
    return {br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/ClusterLOD/reyesPatchVirtualShadowRaster.hlsl",
                L"ReyesPatchVirtualShadowRasterCS", "CLod.ReyesPatchVirtualShadowRaster.PSO", std::move(defines))),
        br::render::CLodPipelineService().DeclareCommandSignature(signature), builder->ShaderResource(m_visibleClustersBuffer).View(), builder->ShaderResource(m_visibleClusterTransformIndicesBuffer).View(),
        builder->ShaderResource(m_diceQueueBuffer).View(), builder->ShaderResource(m_diceQueueCounterBuffer).View(),
        builder->ShaderResource(m_rasterWorkBuffer).View(), builder->ShaderResource(m_rasterWorkCounterBuffer).View(),
        builder->ShaderResource(m_tessTableConfigsBuffer).View(), builder->ShaderResource(m_tessTableVerticesBuffer).View(),
        builder->ShaderResource(m_tessTableTrianglesBuffer).View(), builder->IndirectArguments(m_indirectArgsBuffer),
        builder->UnorderedAccess(m_telemetryBuffer).View(), builder->ShaderResource(m_viewRasterInfoBuffer).View(),
        builder->UnorderedAccess(m_virtualShadowPageTableTexture, org::UavView{static_cast<uint32_t>(org::UAVViewType::Texture2DArrayFull)}).View(), builder->UnorderedAccess(m_virtualShadowPhysicalPagesTexture).View(),
        builder->UnorderedAccess(m_virtualShadowDynamicPagesTexture).View(), builder->ShaderResource(m_virtualShadowClipmapInfoBuffer).View(),
        m_phaseIndex};
}

void ReyesVirtualShadowRasterizationPass::Update(const org::UpdateExecutionContext& executionContext)
{
    auto* updateContext = executionContext.hostData->Get<UpdateContext>();
    auto& context = *updateContext;
    const CLodVirtualShadowResolutionConfig virtualShadowConfig = CLodVirtualShadowBuildRuntimeResolutionConfig();
    m_shadowConfig = virtualShadowConfig;

    const auto numViews = context.ViewCameraBufferSize();
    std::vector<CLodViewRasterInfo> nextViewRasterInfos(numViews);

    for (const auto& viewInfo : CLodViews(context)) {
        const auto cameraIndex = viewInfo.cameraBufferIndex;
        if (cameraIndex >= nextViewRasterInfos.size()) continue;
        CLodViewRasterInfo info{};
        if (viewInfo.IsShadow() && viewInfo.hostLightType == static_cast<uint32_t>(Components::LightType::Directional)) {
            info.scissorMinX = 0u;
            info.scissorMinY = 0u;
            info.scissorMaxX = virtualShadowConfig.virtualResolution;
            info.scissorMaxY = virtualShadowConfig.virtualResolution;
            info.viewportScaleX = 1.0f;
            info.viewportScaleY = 1.0f;
        }
        nextViewRasterInfos[cameraIndex] = info;
    }

    if (m_viewRasterInfos != nextViewRasterInfos) {
        m_viewRasterInfos = std::move(nextViewRasterInfos);
        m_viewRasterInfoBuffer->ResizeStructured(static_cast<uint32_t>(m_viewRasterInfos.size()));
        UploadBufferData(
            m_viewRasterInfos.data(),
            static_cast<uint32_t>(m_viewRasterInfos.size() * sizeof(CLodViewRasterInfo)),
            org::runtime::UploadTarget::FromShared(m_viewRasterInfoBuffer),
            0);
    }
    // The rows are uploaded into a buffer declared by pointer; resizing it is a new backing, which the graph rebinds.
    // Nothing the pass declares depends on the row values.
    m_declaredResourcesChanged = false;
}

bool ReyesVirtualShadowRasterizationPass::DeclaredResourcesChanged() const
{
    return m_declaredResourcesChanged;
}

ReyesVirtualShadowRasterFrame ReyesVirtualShadowRasterizationPass::Prepare(
    const ReyesVirtualShadowRasterBindings&, const org::PassPrepareContext&) const
{
    return {m_shadowConfig.pageTableResolution, m_shadowConfig.virtualResolution};
}

void ReyesVirtualShadowRasterizationPass::Record(const ReyesVirtualShadowRasterBindings& bindings,
    const ReyesVirtualShadowRasterFrame& frame, org::PassRecordContext& recording) {
    const auto index = [&](const org::DeclaredViewToken& token) { return recording.Index(token); };
    org::modules::record::MiscConstants constants{};
    constants[CLOD_REYES_PATCH_RASTER_VISIBLE_CLUSTERS_DESCRIPTOR_INDEX] = index(bindings.visible);
    constants[CLOD_REYES_PATCH_RASTER_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX] = index(bindings.transforms);
    constants[CLOD_REYES_PATCH_RASTER_DICE_QUEUE_COUNTER_DESCRIPTOR_INDEX] = index(bindings.diceCounter);
    constants[CLOD_REYES_PATCH_RASTER_WORK_BUFFER_DESCRIPTOR_INDEX] = index(bindings.work);
    constants[CLOD_REYES_PATCH_RASTER_DICE_QUEUE_DESCRIPTOR_INDEX] = index(bindings.diceQueue);
    constants[CLOD_REYES_PATCH_RASTER_VIEW_RASTER_INFO_DESCRIPTOR_INDEX] = index(bindings.viewInfo);
    constants[CLOD_REYES_PATCH_RASTER_TELEMETRY_DESCRIPTOR_INDEX] = index(bindings.telemetry);
    constants[CLOD_REYES_PATCH_RASTER_PHASE_INDEX] = bindings.phase;
    constants[CLOD_REYES_PATCH_RASTER_WORK_COUNTER_DESCRIPTOR_INDEX] = index(bindings.workCounter);
    constants[CLOD_REYES_PATCH_RASTER_PATCH_INDEX_BASE] = 0u;
    constants[CLOD_REYES_PATCH_RASTER_TESS_TABLE_CONFIGS_DESCRIPTOR_INDEX] = index(bindings.tessConfigs);
    constants[CLOD_REYES_PATCH_RASTER_TESS_TABLE_VERTICES_DESCRIPTOR_INDEX] = index(bindings.tessVertices);
    constants[CLOD_REYES_PATCH_RASTER_TESS_TABLE_TRIANGLES_DESCRIPTOR_INDEX] = index(bindings.tessTriangles);

    constants[CLOD_RASTER_VIRTUAL_SHADOW_PAGE_TABLE_DESCRIPTOR_INDEX] = index(bindings.pageTable);
    constants[CLOD_RASTER_VIRTUAL_SHADOW_CLIPMAP_INFO_DESCRIPTOR_INDEX] = index(bindings.clipmapInfo);
    constants[CLOD_RASTER_VIRTUAL_SHADOW_PHYSICAL_PAGES_DESCRIPTOR_INDEX] = index(bindings.physicalPages);
    constants[CLOD_RASTER_VIRTUAL_SHADOW_DYNAMIC_PAGES_DESCRIPTOR_INDEX] = index(bindings.dynamicPages);
    constants[CLOD_RASTER_VIRTUAL_SHADOW_PAGE_TABLE_RESOLUTION] = frame.pageTableResolution;
    constants[CLOD_RASTER_VIRTUAL_SHADOW_CLIPMAP_COUNT] = CLodVirtualShadowMaxSupportedClipmapCount;
    constants[CLOD_RASTER_VIRTUAL_SHADOW_VIRTUAL_RESOLUTION] = frame.virtualResolution;
    org::modules::record::DispatchComputeIndirect(recording, bindings.pipeline, constants, bindings.commandSignature, bindings.indirectArgs);
}
