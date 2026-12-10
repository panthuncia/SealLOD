#pragma once

#include <functional>
#include <string_view>
#include <unordered_map>
#include "BasicRenderer/Scene/Components.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "../../../generated/BuiltinResources.h"
#include "PostProcessing/Bloom/RenderPasses/BloomSamplePass.h"
#include "PostProcessing/Bloom/RenderPasses/BloomBlendPass.h"
#include "Scene/Views/RenderPasses/PrimaryDepthCopyPass.h"
#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "Integrations/Materials/Evaluation/RenderPasses/ResolveMaterialTextureDescriptorsPass.h"
#include "Integrations/Materials/Evaluation/RenderPasses/TerrainRegionMaterialEvaluationPasses.h"
#include <BasicRenderer/Extensions/IndirectCommand.h>
#include <Materials/SurfaceContract.h>
#include "Lighting/Environment/RenderPasses/brdfIntegrationPass.h"
#include "Integrations/CORTAO/BrCortao.h"
#include "PostProcessing/AmbientOcclusion/RenderPasses/XeGTAODenoisePass.h"
#include "PostProcessing/AmbientOcclusion/RenderPasses/XeGTAOFilterPass.h"
#include "PostProcessing/AmbientOcclusion/RenderPasses/XeGTAOMainPass.h"
#include "Lighting/Clustered/RenderPasses/LightCullingPass.h"
#include "Lighting/Shading/RenderPasses/DeferredShadingPass.h"
#include "Lighting/Environment/RenderPasses/SkyboxRenderPass.h"
#include "PostProcessing/Reflections/RenderPasses/ScreenSpaceReflectionsPass.h"
#include "Lighting/Environment/RenderPasses/SpecularIBLPass.h"
#include "PostProcessing/Reflections/RenderPasses/RayTracedReflectionsPass.h"
#include "Scene/Views/RenderPasses/LinearDepthHistoryCopyPass.h"
#include "Resources/Buffers/Buffer.h"
#include "Render/MemoryIntrospectionAPI.h"
#if BASICRENDERER_HAS_INTEROP_VALIDATION
#include "Validation/SARPInteropValidation.h"
#include "Runtime/Device/DeviceManager.h"
#endif

inline void TagPassTechnique(org::RenderGraph* graph, std::string_view passName, std::string_view techniquePath) {
    graph->SetPassTechnique(std::string(passName), std::string(techniquePath));
}

// Where a resource helper puts what it makes: a graph's registration, or the renderer's frame interface (FrameInterface).
using FrameResourceSink = std::function<void(std::string_view id, std::shared_ptr<org::Resource> resource)>;

inline void CreateDebugVisualizationResources(const FrameResourceSink& sink) {
    auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();

    org::TextureDescription debugVisDesc;
    debugVisDesc.channels = 2;
    debugVisDesc.format = rhi::Format::R32G32_UInt;
    debugVisDesc.hasUAV = true;
    debugVisDesc.uavFormat = rhi::Format::R32G32_UInt;
    debugVisDesc.hasSRV = true;
    debugVisDesc.srvFormat = rhi::Format::R32G32_UInt;
    debugVisDesc.hasNonShaderVisibleUAV = true;
    debugVisDesc.allowAlias = true;
    org::ImageDimensions debugVisDims = { resolution.x, resolution.y, 0, 0 };
    debugVisDesc.imageDimensions.push_back(debugVisDims);
    auto debugVisTex = org::PixelBuffer::CreateSharedUnmaterialized(debugVisDesc);
    debugVisTex->SetName("Debug Visualization");
    org::memory::SetResourceUsageHint(*debugVisTex, "Debug");
    sink(Builtin::DebugVisualization, debugVisTex);
}

inline void CreateDebugVisualizationResources(org::RenderGraph* graph) {
    CreateDebugVisualizationResources([graph](std::string_view id, std::shared_ptr<org::Resource> resource) {
        graph->RegisterResource(id, std::move(resource));
    });
}

// The BRDF LUT is rendered once, in a graph of its own (Renderer::EnsureBrdfLut); the frame graph only reads it.
inline void RegisterBRDFLUT(org::RenderGraph* graph, std::shared_ptr<org::PixelBuffer> lut) {
	graph->RegisterResource(Builtin::BRDFLUT, std::move(lut));
}

inline void RegisterVisUtilResources(org::RenderGraph* graph)
{
    auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
    const uint32_t maxPixels = resolution.x * resolution.y;

    auto& rm = ::ResourceManager::GetInstance();
    (void)rm;

    // Total pixel count buffer (uint[1])
    auto totalPixelCountBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        1,
        sizeof(uint32_t),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    totalPixelCountBuffer->SetAllowAlias(true);
    totalPixelCountBuffer->SetName("VisUtil::TotalPixelCountBuffer");
    org::memory::SetResourceUsageHint(*totalPixelCountBuffer, "Visibility Buffer Resources");
    graph->RegisterResource(materials::evaluation::res::TotalPixelCount, totalPixelCountBuffer);

	// PixelRef: packed pixel coordinates followed by the cached 64-bit visibility key.
    struct PixelRefPOD { uint32_t pixelXY; uint32_t visibilityKey[2]; };
    auto pixelListBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        maxPixels,
        sizeof(PixelRefPOD),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
	pixelListBuffer->SetAllowAlias(true);
    pixelListBuffer->SetName("VisUtil::PixelListBuffer");
    org::memory::SetResourceUsageHint(*pixelListBuffer, "Visibility Buffer Resources");
    graph->RegisterResource(materials::evaluation::res::PixelList, pixelListBuffer);

    // Per material evaluation table row, the descriptor each texture slot samples this frame (ResolveMaterialTextureDescriptorsPass).
    const uint32_t resolvedTextureRows = std::max(MATERIAL_RESOLVED_TEXTURE_MIN_CAPACITY,
        SettingsManager::GetInstance().getSettingGetter<uint32_t>(MaterialResolvedTextureCapacitySettingName)());
    auto resolvedTextureDescriptors = org::Buffer::CreateUnmaterializedStructuredBuffer(
        resolvedTextureRows * MATERIAL_RESOLVED_TEXTURE_UINT4_PER_ROW,
        sizeof(uint32_t) * 4u,
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    resolvedTextureDescriptors->SetAllowAlias(true);
    resolvedTextureDescriptors->SetName("Material::ResolvedTextureDescriptors");
    org::memory::SetResourceUsageHint(*resolvedTextureDescriptors, "Material evaluation buffers");
    graph->RegisterResource(kMaterialResolvedTextureDescriptorsResource, resolvedTextureDescriptors);

    constexpr uint32_t maxTerrainRegions = 65536u;
    auto terrainRegionPixelCountBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        maxTerrainRegions,
        sizeof(uint32_t),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionPixelCountBuffer->SetAllowAlias(true);
    terrainRegionPixelCountBuffer->SetName("VisUtil::TerrainRegionPixelCountBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionPixelCountBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::VisUtil::TerrainRegionPixelCountBuffer", terrainRegionPixelCountBuffer);

    auto terrainRegionOffsetBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        maxTerrainRegions,
        sizeof(uint32_t),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionOffsetBuffer->SetAllowAlias(true);
    terrainRegionOffsetBuffer->SetName("VisUtil::TerrainRegionOffsetBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionOffsetBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::VisUtil::TerrainRegionOffsetBuffer", terrainRegionOffsetBuffer);

    auto terrainRegionWriteCursorBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        maxTerrainRegions,
        sizeof(uint32_t),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionWriteCursorBuffer->SetAllowAlias(true);
    terrainRegionWriteCursorBuffer->SetName("VisUtil::TerrainRegionWriteCursorBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionWriteCursorBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::VisUtil::TerrainRegionWriteCursorBuffer", terrainRegionWriteCursorBuffer);

    auto terrainRegionBlockSumsBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        (maxTerrainRegions + 1023u) / 1024u,
        sizeof(uint32_t),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionBlockSumsBuffer->SetAllowAlias(true);
    terrainRegionBlockSumsBuffer->SetName("VisUtil::TerrainRegionBlockSumsBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionBlockSumsBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::VisUtil::TerrainRegionBlockSumsBuffer", terrainRegionBlockSumsBuffer);

    auto terrainRegionScannedBlockSumsBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        (maxTerrainRegions + 1023u) / 1024u,
        sizeof(uint32_t),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionScannedBlockSumsBuffer->SetAllowAlias(true);
    terrainRegionScannedBlockSumsBuffer->SetName("VisUtil::TerrainRegionScannedBlockSumsBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionScannedBlockSumsBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::VisUtil::TerrainRegionScannedBlockSumsBuffer", terrainRegionScannedBlockSumsBuffer);

    auto terrainRegionTotalPixelCountBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        1,
        sizeof(uint32_t),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionTotalPixelCountBuffer->SetAllowAlias(true);
    terrainRegionTotalPixelCountBuffer->SetName("VisUtil::TerrainRegionTotalPixelCountBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionTotalPixelCountBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::VisUtil::TerrainRegionTotalPixelCountBuffer", terrainRegionTotalPixelCountBuffer);

    auto terrainRegionActiveListBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        maxTerrainRegions,
        sizeof(uint32_t),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionActiveListBuffer->SetAllowAlias(true);
    terrainRegionActiveListBuffer->SetName("VisUtil::TerrainRegionActiveListBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionActiveListBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::VisUtil::TerrainRegionActiveListBuffer", terrainRegionActiveListBuffer);

    auto terrainRegionActiveCountBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        1,
        sizeof(uint32_t),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionActiveCountBuffer->SetAllowAlias(true);
    terrainRegionActiveCountBuffer->SetName("VisUtil::TerrainRegionActiveCountBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionActiveCountBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::VisUtil::TerrainRegionActiveCountBuffer", terrainRegionActiveCountBuffer);

    auto terrainRegionPixelListBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        maxPixels,
        sizeof(PixelRefPOD),
        true,
        false,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionPixelListBuffer->SetAllowAlias(true);
    terrainRegionPixelListBuffer->SetName("VisUtil::TerrainRegionPixelListBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionPixelListBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::VisUtil::TerrainRegionPixelListBuffer", terrainRegionPixelListBuffer);

    auto terrainRegionMaterialEvalCommandBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        maxTerrainRegions,
        sizeof(TerrainRegionMaterialEvaluationIndirectCommand),
        true,
        true,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionMaterialEvalCommandBuffer->SetAllowAlias(true);
    terrainRegionMaterialEvalCommandBuffer->SetName("IndirectCommandBuffers::TerrainRegionMaterialEvaluationCommandBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionMaterialEvalCommandBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::IndirectCommandBuffers::TerrainRegionMaterialEvaluationCommandBuffer", terrainRegionMaterialEvalCommandBuffer);

    auto terrainRegionMaterialEvalCommandBuildDispatchArgsBuffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        1,
        sizeof(D3D12_DISPATCH_ARGUMENTS),
        true,
        true,
        false,
        rhi::HeapType::DeviceLocal);
    terrainRegionMaterialEvalCommandBuildDispatchArgsBuffer->SetAllowAlias(true);
    terrainRegionMaterialEvalCommandBuildDispatchArgsBuffer->SetName("IndirectCommandBuffers::TerrainRegionMaterialEvaluationCommandBuildDispatchArgsBuffer");
    org::memory::SetResourceUsageHint(*terrainRegionMaterialEvalCommandBuildDispatchArgsBuffer, "Visibility Buffer Resources");
    graph->RegisterResource("Builtin::IndirectCommandBuffers::TerrainRegionMaterialEvaluationCommandBuildDispatchArgsBuffer", terrainRegionMaterialEvalCommandBuildDispatchArgsBuffer);

}

// The materials module's classification (materials::evaluation): its passes, in order, under the names the graph's anchors and
// captures use.
inline void BuildVisibilityMaterialBinningPipeline(org::RenderGraph* graph, const MaterialEvaluationBuildInputs& inputs)
{
    using materials::evaluation::Pass;
    using materials::evaluation::Stage;
    const auto options = br::render::MakeBrMaterialEvaluationOptions(inputs, false, false);
    constexpr std::string_view kMaterialGroups = "Primary Visibility::GBuffer Construction::Material Groups";
    const struct { const char* name; Stage stage; std::string_view technique; } passes[] = {
        { "MaterialPixelCounterResetPass", Stage::Reset, kMaterialGroups },
        { "MaterialHistogramPass", Stage::Histogram, kMaterialGroups },
        { "MaterialBlockScanPass", Stage::BlockScan, kMaterialGroups },
        { "MaterialBlockOffsetsPass", Stage::BlockOffsets, kMaterialGroups },
        { "BuildPixelListPass", Stage::PixelList, "Primary Visibility::GBuffer Construction::VisUtil" },
        { "BuildMaterialIndirectCommandBufferPass", Stage::Commands, kMaterialGroups },
    };
    for (const auto& pass : passes) {
        graph->BuildPass<Pass>(pass.name, options, pass.stage);
        TagPassTechnique(graph, pass.name, std::string(pass.technique));
    }
}

inline void BuildTerrainRegionMaterialEvaluationPipeline(org::RenderGraph* graph, const MaterialEvaluationBuildInputs& inputs)
{
    graph->BuildPass<TerrainRegionCounterResetPass>("TerrainRegionCounterResetPass");
    TagPassTechnique(graph, "TerrainRegionCounterResetPass", "Primary Visibility::GBuffer Construction::Terrain Regions");
    graph->BuildPass<TerrainRegionHistogramPass>("TerrainRegionHistogramPass");
    TagPassTechnique(graph, "TerrainRegionHistogramPass", "Primary Visibility::GBuffer Construction::Terrain Regions");
    graph->BuildPass<TerrainRegionBlockScanPass>("TerrainRegionBlockScanPass");
    TagPassTechnique(graph, "TerrainRegionBlockScanPass", "Primary Visibility::GBuffer Construction::Terrain Regions");
    graph->BuildPass<TerrainRegionBlockOffsetsPass>("TerrainRegionBlockOffsetsPass");
    TagPassTechnique(graph, "TerrainRegionBlockOffsetsPass", "Primary Visibility::GBuffer Construction::Terrain Regions");
    graph->BuildPass<TerrainRegionPixelListPass>("TerrainRegionPixelListPass");
    TagPassTechnique(graph, "TerrainRegionPixelListPass", "Primary Visibility::GBuffer Construction::Terrain Regions");
    graph->BuildPass<BuildTerrainRegionMaterialIndirectCommandBuildDispatchArgsPass>("BuildTerrainRegionMaterialIndirectCommandBuildDispatchArgsPass");
    TagPassTechnique(graph, "BuildTerrainRegionMaterialIndirectCommandBuildDispatchArgsPass", "Primary Visibility::GBuffer Construction::Terrain Regions");
    graph->BuildPass<BuildTerrainRegionMaterialIndirectCommandBufferPass>("BuildTerrainRegionMaterialIndirectCommandBufferPass");
    TagPassTechnique(graph, "BuildTerrainRegionMaterialIndirectCommandBufferPass", "Primary Visibility::GBuffer Construction::Terrain Regions");
    graph->BuildPass<EvaluateTerrainRegionMaterialGroupsPass>("EvaluateTerrainRegionMaterialGroupsPass", inputs);
    TagPassTechnique(graph, "EvaluateTerrainRegionMaterialGroupsPass", "Primary Visibility::GBuffer Construction::Terrain Regions");
}

inline void BuildResolveMaterialTextureDescriptorsPass(org::RenderGraph* graph)
{
    graph->BuildPass<ResolveMaterialTextureDescriptorsPass>("ResolveMaterialTextureDescriptorsPass");
    TagPassTechnique(graph, "ResolveMaterialTextureDescriptorsPass", "Primary Visibility::GBuffer Construction::Material Groups");
}

inline void BuildMaterialEvaluationPipeline(org::RenderGraph* graph, const MaterialEvaluationBuildInputs& inputs, bool terrainRvt,
    bool terrainRegion)
{
    BuildResolveMaterialTextureDescriptorsPass(graph);
    graph->BuildPass<materials::evaluation::Pass>("EvaluateMaterialGroupsPass", br::render::MakeBrMaterialEvaluationOptions(inputs, terrainRvt, terrainRegion),
        materials::evaluation::Stage::Evaluate);
    TagPassTechnique(graph, "EvaluateMaterialGroupsPass", "Primary Visibility::GBuffer Construction::Material Groups");
}

inline void RegisterGTAOResources(org::RenderGraph* graph) {
    auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
    constexpr uint64_t gtaoAliasPoolID = 1;

    org::TextureDescription workingDepthsDesc;
    workingDepthsDesc.arraySize = 1;
    workingDepthsDesc.channels = 1;
    workingDepthsDesc.isCubemap = false;
    workingDepthsDesc.hasUAV = true;
	workingDepthsDesc.hasSRV = true;
    workingDepthsDesc.format = rhi::Format::R32_Float;
    workingDepthsDesc.generateMipMaps = true;
    workingDepthsDesc.allowAlias = true;
    org::ImageDimensions dims1 = { resolution.x, resolution.y, 0, 0 };
    workingDepthsDesc.imageDimensions.push_back(dims1);
    auto workingDepths = org::PixelBuffer::CreateSharedUnmaterialized(workingDepthsDesc);
    //workingDepths->SetAliasingPool(gtaoAliasPoolID);
    org::memory::SetResourceUsageHint(*workingDepths, "GTAO resources");
    workingDepths->SetName("GTAO Working Depths");

    org::TextureDescription workingEdgesDesc;
    workingEdgesDesc.arraySize = 1;
    workingEdgesDesc.channels = 1;
    workingEdgesDesc.isCubemap = false;
    workingEdgesDesc.hasUAV = true;
	workingEdgesDesc.hasSRV = true;
    workingEdgesDesc.format = rhi::Format::R8_UNorm;
    workingEdgesDesc.generateMipMaps = false;
    workingEdgesDesc.imageDimensions.push_back(dims1);
	workingEdgesDesc.allowAlias = true;
    auto workingEdges = org::PixelBuffer::CreateSharedUnmaterialized(workingEdgesDesc);
    org::memory::SetResourceUsageHint(*workingEdges, "GTAO resources");
    workingEdges->SetName("GTAO Working Edges");

    org::TextureDescription workingAOTermDesc;
    workingAOTermDesc.arraySize = 1;
    workingAOTermDesc.channels = 1;
    workingAOTermDesc.isCubemap = false;
    workingAOTermDesc.hasUAV = true;
	workingAOTermDesc.hasSRV = true;
    workingAOTermDesc.format = rhi::Format::R8_UInt;
    workingAOTermDesc.generateMipMaps = false;
    workingAOTermDesc.imageDimensions.push_back(dims1);
    workingAOTermDesc.allowAlias = true;
    auto workingAOTerm1 = org::PixelBuffer::CreateSharedUnmaterialized(workingAOTermDesc);
    workingAOTerm1->SetName("GTAO Working AO Term 1");
    org::memory::SetResourceUsageHint(*workingAOTerm1, "GTAO resources");
    auto workingAOTerm2 = org::PixelBuffer::CreateSharedUnmaterialized(workingAOTermDesc);
    workingAOTerm2->SetName("GTAO Working AO Term 2");
    org::memory::SetResourceUsageHint(*workingAOTerm2, "GTAO resources");
    std::shared_ptr<org::PixelBuffer> outputAO = org::PixelBuffer::CreateSharedUnmaterialized(workingAOTermDesc);
    //outputAO->SetAliasingPool(gtaoAliasPoolID);
    outputAO->SetName("GTAO Output AO Term");
    org::memory::SetResourceUsageHint(*outputAO, "GTAO resources");

    graph->RegisterResource(Builtin::GTAO::WorkingAOTerm1, workingAOTerm1);
    graph->RegisterResource(Builtin::GTAO::WorkingAOTerm2, workingAOTerm2);
    graph->RegisterResource(Builtin::GTAO::OutputAOTerm, outputAO);
    graph->RegisterResource(Builtin::GTAO::WorkingDepths, workingDepths);
    graph->RegisterResource(Builtin::GTAO::WorkingEdges, workingEdges);
}

inline void BuildGTAOPipeline(org::RenderGraph* graph, const Components::Camera* currentCamera) {
    auto GTAOConstantBuffer = CreateIndexedConstantBuffer(sizeof(GTAOInfo),"GTAO constants");

    graph->RegisterResource("Builtin::GTAO::ConstantsBuffer", GTAOConstantBuffer);

    graph->BuildPass<GTAOFilterPass>("GTAOFilterPass"); // Depth filter pass
    TagPassTechnique(graph, "GTAOFilterPass", "Post Process::GTAO");

    graph->BuildPass<GTAOMainPass>("GTAOMainPass"); // Main pass
    TagPassTechnique(graph, "GTAOMainPass", "Post Process::GTAO");

    graph->BuildPass<GTAODenoisePass>("GTAODenoisePass"); // Denoise pass
    TagPassTechnique(graph, "GTAODenoisePass", "Post Process::GTAO");
}

// CORTAO (Plugins/CORTAO, docs/lighting.md "Ambient occlusion"): its resources and three passes, writing cortao::res::OutputAO.
inline void BuildCORTAOPipeline(org::RenderGraph* graph) {
    cortao::AddPasses(*graph, br::render::MakeBrCortaoOptions());
    for (const std::string_view pass : { cortao::kPrepassName, cortao::kMainPassName, cortao::kFilterPassName }) {
        TagPassTechnique(graph, pass, "Post Process::CORTAO");
    }
}

// The light grid (docs/lighting.md "The light grid"): its buffers, sized from the render resolution, the grid settings and
// the capacities Renderer::Update grows, and its three passes.
inline void BuildLightClusteringPipeline(org::RenderGraph* graph, bool forwardLists) {
    auto& settings = SettingsManager::GetInstance();
    const auto resolution = settings.getSettingGetter<DirectX::XMUINT2>("renderResolution")();
    const LightGridShape shape = MakeLightGridShape(resolution.x, resolution.y,
        settings.getSettingGetter<uint32_t>(LightGridTileSizeSettingName)(), settings.getSettingGetter<uint32_t>(LightGridSlicesSettingName)());
    LightGridCapacities capacities;
    capacities.indices = std::max(LightGridMinIndexCapacity, settings.getSettingGetter<uint32_t>(LightGridIndexCapacitySettingName)());
    capacities.records = std::max(LightGridMinRecordCapacity, settings.getSettingGetter<uint32_t>(LightGridRecordCapacitySettingName)());

    const auto registerBuffer = [&](std::string_view id, uint32_t elements, uint32_t stride, const char* name) {
        auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(elements, stride, true, false, false, rhi::HeapType::DeviceLocal);
        buffer->SetAllowAlias(true);
        buffer->SetName(name);
        org::memory::SetResourceUsageHint(*buffer, "Lighting buffers");
        graph->RegisterResource(id, buffer);
    };
    registerBuffer(Builtin::Light::GridCells, shape.Cells(), sizeof(uint32_t) * 2u, "Light grid cells");
    registerBuffer(Builtin::Light::GridDepthBounds, shape.Cells() + shape.Tiles(), sizeof(uint32_t) * 2u, "Light grid depth bounds");
    registerBuffer(Builtin::Light::GridIndices, capacities.indices, sizeof(uint32_t), "Light grid indices");
    registerBuffer(Builtin::Light::CullingRecords, capacities.records, sizeof(LightCullingRecord), "Light culling records");

    graph->BuildPass<LightGridPreparePass>("LightGridPreparePass", capacities);
    TagPassTechnique(graph, "LightGridPreparePass", "Lighting::Clustered Lighting");
    graph->BuildPass<LightGridDepthBoundsPass>("LightGridDepthBoundsPass");
    TagPassTechnique(graph, "LightGridDepthBoundsPass", "Lighting::Clustered Lighting");
    graph->BuildPass<LightCullingPass>("LightCullingPass", capacities, forwardLists);
    TagPassTechnique(graph, "LightCullingPass", "Lighting::Clustered Lighting");
}


inline void BuildLinearDepthHistoryCopyPass(org::RenderGraph* graph, br::render::IDepthHistoryService* historyService) {
    graph->BuildPass<LinearDepthHistoryCopyPass>("LinearDepthHistoryCopyPass", historyService);
    TagPassTechnique(graph, "LinearDepthHistoryCopyPass", "Post Process::Depth History");
}

inline void BuildPrimaryPass(org::RenderGraph* graph, Environment* currentEnvironment, bool hasBoundEnvironment = false,
    bool stochasticLighting = false) {

	bool gtaoEnabled = SettingsManager::GetInstance().getSettingGetter<bool>("enableGTAO")();
	// Uses existing GBuffer resources
    const bool renderSkybox = currentEnvironment != nullptr || hasBoundEnvironment;
    // Slab dispatch classification (P4.2), off by default.
    const auto dispatch = br::render::slab_tiles::ReadDeferredDispatch();
    if (dispatch != br::render::slab_tiles::DeferredDispatch::Grid) {
        br::render::slab_tiles::RegisterResources(graph);
        graph->BuildPass<br::render::slab_tiles::ResetPass>("SlabTileResetPass");
        graph->BuildPass<br::render::slab_tiles::ClassifyPass>("SlabTileClassifyPass", dispatch);
        graph->BuildPass<br::render::slab_tiles::FinalizePass>("SlabTileFinalizePass");
        for (const char* pass : { "SlabTileResetPass", "SlabTileClassifyPass", "SlabTileFinalizePass" }) {
            TagPassTechnique(graph, pass, "Lighting::Primary Shading");
        }
    }
    graph->BuildPass<DeferredShadingPass>("DeferredShadingPass", renderSkybox, stochasticLighting, dispatch);
    TagPassTechnique(graph, "DeferredShadingPass", "Lighting::Primary Shading");

    // DeferredShading's background branch renders the skybox using the same
    // final opaque-depth classification, avoiding a second full-screen pass.
}

// The bloom mip chain at the output size. Post's bloom passes write it and Overlay's tonemapping reads it, so every build of one
// output size takes the same object (ResolutionObjects::bloom).
inline std::shared_ptr<org::PixelBuffer> CreateBloomTexture(DirectX::XMUINT2 resolution) {
    org::TextureDescription bloomDesc;
    bloomDesc.arraySize = 1;
    bloomDesc.channels = 4;
    bloomDesc.isCubemap = false;
    bloomDesc.hasRTV = true;
    bloomDesc.hasSRV = true;
    bloomDesc.format = rhi::Format::R16G16B16A16_Float;
    bloomDesc.generateMipMaps = true;
    bloomDesc.imageDimensions.push_back({ resolution.x, resolution.y, 0, 0 });
    // This remains separate from the single-mip Streamline output, but can
    // participate in the render graph's enhanced-barrier aliasing model.
    bloomDesc.allowAlias = true;
    auto bloomTexture = org::PixelBuffer::CreateSharedUnmaterialized(bloomDesc);
    bloomTexture->SetName("Bloom Texture");
    org::memory::SetResourceUsageHint(*bloomTexture, "Post-Processing resources");
    return bloomTexture;
}

// bloomTexture: the build's (ResolutionObjects::bloom), or null for one of the graph's own.
inline void BuildBloomPipeline(org::RenderGraph* graph, std::shared_ptr<org::PixelBuffer> bloomTexture = nullptr) {
	auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("outputResolution")();
    if (!bloomTexture) bloomTexture = CreateBloomTexture(resolution);
    graph->RegisterResource(Builtin::PostProcessing::BloomTexture, bloomTexture);

    // Calculate max mips
	unsigned int maxBloomMips = static_cast<unsigned int>(std::log2(std::max(resolution.x, resolution.y))) + 1;
    unsigned int numBloomMips = 5;
	if (maxBloomMips < numBloomMips) {
		numBloomMips = maxBloomMips; // Limit to max mips
	}

	// Downsample numBloomMips mips of the HDR color target
    for (unsigned int i = 0; i < numBloomMips; i++) {
        const std::string passName = "BloomDownsamplePass" + std::to_string(i);
		auto& builder = graph->BuildPass<BloomSamplePass>(passName, BloomSamplePassInputs{ i, false });
#if BASICRENDERER_HAS_INTEROP_VALIDATION
		br::validation::SARPInteropValidation::ApplyPassPolicy(
			passName, builder, DeviceManager::GetInstance().GetPeerBackend());
#endif
        graph->SetPassTechnique(passName, "Post Process::Bloom");
    }

	// Upsample numBloomMips - 1 mips of the HDR color target, starting from the last mip
    // The final mip-2 to mip-1 accumulation is folded into the full-resolution
    // blend pass, avoiding a separate half-resolution render pass.
    for (unsigned int i = numBloomMips-1; i > 1; i--) {
        const std::string passName = "BloomUpsamplePass" + std::to_string(i);
        graph->BuildPass<BloomSamplePass>(passName, BloomSamplePassInputs{ i, true });
        graph->SetPassTechnique(passName, "Post Process::Bloom");
    }
    
    // Tonemapping composites mip 1 plus the accumulated mip 2 directly while
    // it already reads the full-resolution HDR source. This avoids another
    // full-resolution HDR read/modify/write pass.
}

// The canonical surface's planes and records (the materials module's surface contract, Materials/SurfaceContract.h), at render
// resolution. BasicRenderer names them through Builtin::Surface, which must stay the module's names (MM8).
static_assert(Builtin::Surface::BaseColorOpacity == ::materials::surface::BaseColorOpacity);
static_assert(Builtin::Surface::NormalRoughness == ::materials::surface::NormalRoughness);
static_assert(Builtin::Surface::SpecularAo == ::materials::surface::SpecularAo);
static_assert(Builtin::Surface::Emissive == ::materials::surface::Emissive);
static_assert(Builtin::Surface::Motion == ::materials::surface::Motion);
static_assert(Builtin::Surface::DeviceDepth == ::materials::surface::DeviceDepth);
static_assert(Builtin::Surface::Identity == ::materials::surface::Identity);
static_assert(Builtin::Surface::Records == ::materials::surface::Records);
static_assert(Builtin::Surface::SlabHeader == ::materials::surface::SlabHeader);
static_assert(Builtin::Surface::RecordOffset == ::materials::surface::RecordOffset);
static_assert(Builtin::Surface::RecordPool == ::materials::surface::RecordPool);
static_assert(Builtin::Surface::RecordCursor == ::materials::surface::RecordCursor);

inline void CreateCanonicalSurfaceResources(const FrameResourceSink& sink)
{
    const auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
    ::materials::surface::CreateTargets(resolution.x, resolution.y, sink);
}

inline void CreateCanonicalSurfaceResources(org::RenderGraph* graph)
{
    CreateCanonicalSurfaceResources([graph](std::string_view id, std::shared_ptr<org::Resource> resource) {
        graph->RegisterResource(id, std::move(resource));
    });
}

inline void BuildSSRPasses(org::RenderGraph* graph) {
	auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();

    org::TextureDescription ssrDesc;
    ssrDesc.arraySize = 1;
    ssrDesc.channels = 4;
    ssrDesc.isCubemap = false;
    ssrDesc.hasRTV = true;
    ssrDesc.format = rhi::Format::R16G16B16A16_Float;
    ssrDesc.generateMipMaps = false;
    ssrDesc.hasSRV = true;
    ssrDesc.srvFormat = rhi::Format::R16G16B16A16_Float;
	ssrDesc.hasUAV = true;
	ssrDesc.uavFormat = rhi::Format::R16G16B16A16_Float;
	ssrDesc.hasNonShaderVisibleUAV = true; // For ClearUnorderedAccessView
    org::ImageDimensions dims = { resolution.x, resolution.y, 0, 0 };
    ssrDesc.imageDimensions.push_back(dims);
    ssrDesc.allowAlias = true;
    auto ssrTexture = org::PixelBuffer::CreateSharedUnmaterialized(ssrDesc);
    ssrTexture->SetName("SSR Texture");
    org::memory::SetResourceUsageHint(*ssrTexture, "Post-Processing resources");
	graph->RegisterResource(Builtin::PostProcessing::ScreenSpaceReflections, ssrTexture);

    graph->BuildPass<ScreenSpaceReflectionsPass>("Screen-Space Reflections Pass");
    TagPassTechnique(graph, "Screen-Space Reflections Pass", "Post Process::Screen-Space Reflections");

    graph->BuildPass<SpecularIBLPass>("Specular IBL & SSR Composite Pass");
    TagPassTechnique(graph, "Specular IBL & SSR Composite Pass", "Post Process::Screen-Space Reflections");
}

inline void BuildRayTracedReflectionPasses(org::RenderGraph* graph, std::shared_ptr<org::ResourceGroup> slabs, bool terrainRvt) {
    auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();

    org::TextureDescription rtReflectionDesc;
    rtReflectionDesc.arraySize = 1;
    rtReflectionDesc.channels = 4;
    rtReflectionDesc.isCubemap = false;
    rtReflectionDesc.hasRTV = true;
    rtReflectionDesc.format = rhi::Format::R16G16B16A16_Float;
    rtReflectionDesc.generateMipMaps = false;
    rtReflectionDesc.hasSRV = true;
    rtReflectionDesc.srvFormat = rhi::Format::R16G16B16A16_Float;
    rtReflectionDesc.hasUAV = true;
    rtReflectionDesc.uavFormat = rhi::Format::R16G16B16A16_Float;
    rtReflectionDesc.hasNonShaderVisibleUAV = true;
    rtReflectionDesc.imageDimensions.push_back({ resolution.x, resolution.y, 0, 0 });
    rtReflectionDesc.allowAlias = true;

    auto rtReflectionTexture = org::PixelBuffer::CreateSharedUnmaterialized(rtReflectionDesc);
    rtReflectionTexture->SetName("Ray Traced Reflections Texture");
    org::memory::SetResourceUsageHint(*rtReflectionTexture, "Post-Processing resources");
    graph->RegisterResource(Builtin::PostProcessing::ScreenSpaceReflections, rtReflectionTexture);

    // Trace, classify the hits by program and evaluate them into the hit surface, then shade (RayTracedReflectionsPass.h; stage 7).
    auto hits = RayTracedReflectionsPass::CreateHitBuffer();
    ::materials::surface::CreateTargets(resolution.x, resolution.y, [graph](std::string_view name, std::shared_ptr<org::Resource> resource) {
        graph->RegisterResource(br::render::BrRayHitResourceName(name), std::move(resource));
    });
    {
        struct PixelRefPOD { uint32_t pixelXY; uint32_t visibilityKey[2]; };
        auto pixelList = org::Buffer::CreateUnmaterializedStructuredBuffer(uint64_t(resolution.x) * resolution.y, sizeof(PixelRefPOD), true,
            false, false, rhi::HeapType::DeviceLocal);
        pixelList->SetAllowAlias(true);
        pixelList->SetName("ReflectionHits::PixelListBuffer");
        graph->RegisterResource(br::render::BrRayHitResourceName(materials::evaluation::res::PixelList), pixelList);
        auto total = org::Buffer::CreateUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false, rhi::HeapType::DeviceLocal);
        total->SetAllowAlias(true);
        total->SetName("ReflectionHits::TotalPixelCountBuffer");
        graph->RegisterResource(br::render::BrRayHitResourceName(materials::evaluation::res::TotalPixelCount), total);
    }
    graph->BuildPass<RayTracedReflectionsPass>("Ray Traced Reflections Pass", RayTracedReflectionsPass::Mode::Trace, hits, slabs, terrainRvt);
    TagPassTechnique(graph, "Ray Traced Reflections Pass", "Ray Tracing::Reflections");
    {
        using materials::evaluation::Pass;
        using materials::evaluation::Stage;
        const auto options = br::render::MakeBrMaterialHitEvaluationOptions(slabs, hits, terrainRvt);
        const struct { const char* name; Stage stage; } passes[] = {
            { "ReflectionHitCounterResetPass", Stage::Reset },
            { "ReflectionHitHistogramPass", Stage::Histogram },
            { "ReflectionHitBlockScanPass", Stage::BlockScan },
            { "ReflectionHitBlockOffsetsPass", Stage::BlockOffsets },
            { "ReflectionHitPixelListPass", Stage::PixelList },
            { "ReflectionHitCommandsPass", Stage::Commands },
            { "ReflectionHitEvaluatePass", Stage::Evaluate },
        };
        for (const auto& pass : passes) {
            graph->BuildPass<Pass>(pass.name, options, pass.stage);
            TagPassTechnique(graph, pass.name, "Ray Tracing::Reflections");
        }
    }
    graph->BuildPass<RayTracedReflectionsPass>("Ray Traced Reflections Shade Pass", RayTracedReflectionsPass::Mode::Shade, hits, std::move(slabs),
        terrainRvt);
    TagPassTechnique(graph, "Ray Traced Reflections Shade Pass", "Ray Tracing::Reflections");

    graph->BuildPass<SpecularIBLPass>("Specular IBL & RT Reflections Composite Pass");
    TagPassTechnique(graph, "Specular IBL & RT Reflections Composite Pass", "Ray Tracing::Reflections");
}
