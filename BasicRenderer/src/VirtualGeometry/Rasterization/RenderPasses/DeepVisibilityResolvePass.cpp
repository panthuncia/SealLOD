#include "VirtualGeometry/Rasterization/RenderPasses/DeepVisibilityResolvePass.h"
#include "Render/PassBuilders.h"

#include <bit>

#include "Pipeline/PipelineState/PSOManager.h"
#include "Scene/Views/ViewManager.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "VirtualGeometry/GraphIntegration/CLodViewTables.h"
#include "VirtualGeometry/Integration/CLodHost.h"
#include "../shaders/PerPassRootConstants/clodDeepVisibilityResolveRootConstants.h"
#include "../shaders/PerPassRootConstants/visUtilRootConstants.h"

DeepVisibilityResolvePass::DeepVisibilityResolvePass(
    std::shared_ptr<org::Buffer> visibleClustersBuffer,
    std::shared_ptr<org::Buffer> reyesDiceQueueBuffer,
    std::shared_ptr<org::Buffer> reyesTessTableConfigsBuffer,
    std::shared_ptr<org::Buffer> reyesTessTableVerticesBuffer,
    std::shared_ptr<org::Buffer> reyesTessTableTrianglesBuffer,
    std::shared_ptr<org::Buffer> deepVisibilityNodesBuffer,
    std::shared_ptr<org::Buffer> deepVisibilityCounterBuffer,
    std::shared_ptr<org::Buffer> deepVisibilityOverflowCounterBuffer,
    std::shared_ptr<org::Buffer> deepVisibilityStatsBuffer,
    uint32_t patchVisibilityIndexBase)
    : m_visibleClustersBuffer(std::move(visibleClustersBuffer))
    , m_reyesDiceQueueBuffer(std::move(reyesDiceQueueBuffer))
    , m_reyesTessTableConfigsBuffer(std::move(reyesTessTableConfigsBuffer))
    , m_reyesTessTableVerticesBuffer(std::move(reyesTessTableVerticesBuffer))
    , m_reyesTessTableTrianglesBuffer(std::move(reyesTessTableTrianglesBuffer))
    , m_deepVisibilityNodesBuffer(std::move(deepVisibilityNodesBuffer))
    , m_deepVisibilityCounterBuffer(std::move(deepVisibilityCounterBuffer))
    , m_deepVisibilityOverflowCounterBuffer(std::move(deepVisibilityOverflowCounterBuffer))
    , m_deepVisibilityStatsBuffer(std::move(deepVisibilityStatsBuffer))
    , m_patchVisibilityIndexBase(patchVisibilityIndexBase)
{
    m_getPunctualLightingEnabled = br::render::CLodBoolSettingGetter("enablePunctualLighting");
    // Whether the virtual shadow map is built, not just shadows on: stochastic lighting replaces it (Renderer::VirtualShadowMapsActive).
    m_getShadowsEnabled = br::render::CLodBoolSettingGetter("virtualShadowMapsActive");
}

DeepVisibilityResolveBindings DeepVisibilityResolvePass::Declare(org::PassBuilder& declaration)
{
    declaration.PreferQueue(org::QueueKind::Compute).AutomaticQueueAssignment();
    auto* builder = &declaration;
    const bool shadowsEnabled = m_getShadowsEnabled ? m_getShadowsEnabled() : false;
    builder->ShaderResource(
            CLodIn::TransparentShading::Light::BufferGroup,
            CLodIn::Scene::ObjectTransforms,
            CLodIn::Scene::NormalMatrices,
            CLodIn::Scene::MeshRecords, CLod::MaterialPalettes, CLod::AssemblyMaterialBases,
            CLodIn::Scene::MeshTemplates,
            CLodIn::Scene::DrawRecords,
            CLodIn::Scene::InstanceTransforms,
            CLodIn::Material::MaterialData,
            CLodIn::Material::OpenPBRData,
            CLodIn::Material::TextureStreamingMetadata,
            CLodIn::TransparentShading::Environment::PrefilteredCubemapsGroup,
            CLodIn::TransparentShading::Environment::InfoBuffer,
            CLodIn::View::Cameras,
            CLodIn::TransparentShading::Light::ActiveLightIndices,
            CLodIn::TransparentShading::Light::InfoBuffer,
            CLodIn::TransparentShading::Light::DirectionalLightCascadeBuffer,
            CLodIn::TransparentShading::Light::GridCells,
            CLodIn::TransparentShading::Light::GridIndices,
            CLodIn::TransparentShading::OpenPBR::FuzzLTC,
            CLodIn::TransparentShading::OpenPBR::IdealMetalEnergyComplement,
            CLodIn::TransparentShading::OpenPBR::IdealMetalAverageEnergyComplement,
            CLodIn::TransparentShading::OpenPBR::OpaqueDielectricAverageEnergyComplement,
            CLod::Offsets,
            CLod::GroupChunks,
            CLod::Groups,
            CLod::MeshMetadata,
            CLod::AssemblyTransforms,
            CLod::AssemblyBoneRemaps,
            CLod::AssemblyBoneRemapIndices,
            CLodIn::Deformation::BoneTransforms,
            CLodIn::Deformation::SkinningInstanceInfo,
            CLodIn::TransparentShading::Noise::BlueNoise2D);
    builder->ShaderResource(CLodIn::TransparentShading::OpenPBR::OpaqueDielectricEnergyComplement,
        org::SrvView{static_cast<uint32_t>(org::SRVViewType::Texture2DArrayFull)});
    builder->UnorderedAccess(CLodIn::Material::TextureStreamingFeedback);
    builder->UnorderedAccess(CLodIn::Outputs::HDRColor);
    builder->UnorderedAccess(CLodIn::Outputs::DebugVisualization);

    DeepVisibilityResolveBindings bindings;
    bindings.visibleClusters = builder->ShaderResource(m_visibleClustersBuffer);
    bindings.nodes = builder->ShaderResource(m_deepVisibilityNodesBuffer);
    bindings.counter = builder->ShaderResource(m_deepVisibilityCounterBuffer);
    bindings.overflow = builder->ShaderResource(m_deepVisibilityOverflowCounterBuffer);
    bindings.stats = builder->UnorderedAccess(m_deepVisibilityStatsBuffer);

    if (shadowsEnabled) {
        builder->ShaderResource(
            CLodVsm::ClipmapInfo,
            CLodVsm::DirectionalPageViewInfo,
            CLodVsm::PageMetadata,
            CLodVsm::PhysicalPages,
		    CLodVsm::CompactMainCamera,
            CLodVsm::CompactShadowCameras);
        builder->ShaderResource(CLodVsm::PageTable,
            org::SrvView{static_cast<uint32_t>(org::SRVViewType::Texture2DArrayFull)});
    }

    if (m_reyesDiceQueueBuffer) {
        bindings.diceQueue = builder->ShaderResource(m_reyesDiceQueueBuffer);
        bindings.hasDiceQueue = true;
    }

    if (m_reyesTessTableConfigsBuffer && m_reyesTessTableVerticesBuffer && m_reyesTessTableTrianglesBuffer) {
        bindings.tessConfigs = builder->ShaderResource(m_reyesTessTableConfigsBuffer);
        bindings.tessVertices = builder->ShaderResource(m_reyesTessTableVerticesBuffer);
        bindings.tessTriangles = builder->ShaderResource(m_reyesTessTableTrianglesBuffer);
        bindings.hasTessTables = true;
    }

    if (m_primaryHeadPointerTexture) {
        bindings.headPointers = builder->ShaderResource(m_primaryHeadPointerTexture);
    }

    builder->ConstantBuffer(CLodIn::View::FrameConstants);
    bindings.patchIndexBase = m_patchVisibilityIndexBase;
    bindings.width = m_renderWidth;
    bindings.height = m_renderHeight;
    bindings.globalPsoFlags = m_globalPsoFlags;
    bindings.ready = m_primaryHeadPointerTexture && m_pHDRTarget;
    bindings.shadows = shadowsEnabled;
    bindings.punctualLights = m_getPunctualLightingEnabled ? m_getPunctualLightingEnabled() : false;
    bindings.useNormalMaps = CLodReyesUseNormalMaps();
    bindings.terrainNormalBlend = CLodReyesTerrainNormalBlend();
    bindings.terrainNormalMipBias = CLodReyesTerrainNormalMipBias();
    bindings.objectNormalMapBlend = CLodReyesObjectNormalMapBlend();
    return bindings;
}

void DeepVisibilityResolvePass::Initialize()
{
    m_pHDRTarget = m_resourceRegistryView->RequestPtr<org::PixelBuffer>(CLodIn::Outputs::HDRColor);
}

void DeepVisibilityResolvePass::Update(const org::UpdateExecutionContext& executionContext)
{
    auto* updateContext = executionContext.hostData->Get<UpdateContext>();
    auto& context = *updateContext;
    m_renderWidth = context.renderResolution.x;
    m_renderHeight = context.renderResolution.y;
    m_globalPsoFlags = context.globalPSOFlags;

    std::shared_ptr<org::PixelBuffer> primaryHeadPointers;
    for (const auto& view : CLodViews(context)) if (view.IsPrimary()) {
        primaryHeadPointers = view.deepVisibilityHeads;
        break;
    }

    m_declaredResourcesChanged = m_primaryHeadPointerTexture != primaryHeadPointers;
    m_primaryHeadPointerTexture = std::move(primaryHeadPointers);
}

bool DeepVisibilityResolvePass::DeclaredResourcesChanged() const
{
    return m_declaredResourcesChanged;
}

DeepVisibilityResolveFrame DeepVisibilityResolvePass::Prepare(
    const DeepVisibilityResolveBindings& bindings, const org::PassPrepareContext&) const
{
    if (!bindings.ready) return {};
    return {PSOManager::GetInstance().GetClusterLODDeepVisibilityResolvePSO(bindings.globalPsoFlags), true};
}

void DeepVisibilityResolvePass::Record(const DeepVisibilityResolveBindings& bindings,
    const DeepVisibilityResolveFrame& frame, org::PassRecordContext& context) {
    if (!frame.ready) return;
    br::render::MiscConstants constants{};
    constants[MiscShadowingMode] = static_cast<uint32_t>(bindings.shadows ? ShadowingMode::VirtualShadowMaps : ShadowingMode::None);
    constants[MiscEnablePunctualLights] = bindings.punctualLights;
    constants[MiscScreenSpaceAOMode] = static_cast<uint32_t>(ScreenSpaceAOMode::Off); // Transparent shading never reads screen-space AO.
    constants[CLOD_DEEP_VISIBILITY_RESOLVE_HEAD_POINTER_DESCRIPTOR_INDEX] = context.Index(bindings.headPointers);
    constants[CLOD_DEEP_VISIBILITY_RESOLVE_NODE_BUFFER_DESCRIPTOR_INDEX] = context.Index(bindings.nodes);
    constants[CLOD_DEEP_VISIBILITY_RESOLVE_COUNTER_DESCRIPTOR_INDEX] = context.Index(bindings.counter);
    constants[CLOD_DEEP_VISIBILITY_RESOLVE_OVERFLOW_COUNTER_DESCRIPTOR_INDEX] = context.Index(bindings.overflow);
    constants[VISBUF_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX] = context.Index(bindings.visibleClusters);
    constants[CLOD_DEEP_VISIBILITY_RESOLVE_STATS_DESCRIPTOR_INDEX] = context.Index(bindings.stats);
    constants[VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX] = bindings.hasDiceQueue ? context.Index(bindings.diceQueue) : 0xFFFFFFFFu;
    constants[VISBUF_REYES_PATCH_INDEX_BASE] = bindings.patchIndexBase;
    constants[VISBUF_REYES_TESS_TABLE_CONFIGS_DESCRIPTOR_INDEX] = bindings.hasTessTables ? context.Index(bindings.tessConfigs) : 0xFFFFFFFFu;
    constants[VISBUF_REYES_TESS_TABLE_VERTICES_DESCRIPTOR_INDEX] = bindings.hasTessTables ? context.Index(bindings.tessVertices) : 0xFFFFFFFFu;
    constants[VISBUF_REYES_TESS_TABLE_TRIANGLES_DESCRIPTOR_INDEX] = bindings.hasTessTables ? context.Index(bindings.tessTriangles) : 0xFFFFFFFFu;
    constants[VISBUF_REYES_USE_NORMAL_MAPS] = bindings.useNormalMaps ? 1u : 0u;
    constants[VISBUF_REYES_TERRAIN_NORMAL_BLEND_AS_UINT] = std::bit_cast<uint32_t>(bindings.terrainNormalBlend);
    constants[VISBUF_REYES_TERRAIN_NORMAL_MIP_BIAS] = static_cast<uint32_t>(bindings.terrainNormalMipBias);
    constants[VISBUF_REYES_OBJECT_NORMAL_MAP_BLEND_AS_UINT] = std::bit_cast<uint32_t>(bindings.objectNormalMapBlend);
    br::render::DispatchCompute(context, frame.pipeline, constants,
        (bindings.width + 7u) / 8u, (bindings.height + 7u) / 8u);
}
