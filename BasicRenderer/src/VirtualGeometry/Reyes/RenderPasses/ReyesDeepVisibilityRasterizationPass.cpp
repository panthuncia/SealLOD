#include "VirtualGeometry/Reyes/RenderPasses/ReyesDeepVisibilityRasterizationPass.h"
#include "Render/PassBuilders.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <string_view>

#include "Scene/Views/ViewManager.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Render/Runtime/UploadTypes.h"
#include "BasicRenderer/Diagnostics/TerrainRvtTelemetry.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "Resources/Buffers/Buffer.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "../shaders/PerPassRootConstants/clodReyesDeepVisibilityRasterRootConstants.h"
#include "../shaders/PerPassRootConstants/clodReyesPatchRasterRootConstants.h"

namespace {
constexpr uint32_t kDeepVisibilityAverageFragmentsPerPixel = 5u;
}

ReyesDeepVisibilityRasterizationPass::ReyesDeepVisibilityRasterizationPass(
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
    std::shared_ptr<org::Buffer> deepVisibilityNodesBuffer,
    std::shared_ptr<org::Buffer> deepVisibilityCounterBuffer,
    std::shared_ptr<org::Buffer> deepVisibilityOverflowCounterBuffer,
    std::shared_ptr<org::ResourceGroup> slabResourceGroup,
    std::string_view resourceName,
    uint32_t patchVisibilityIndexBase)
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
    , m_deepVisibilityNodesBuffer(std::move(deepVisibilityNodesBuffer))
    , m_deepVisibilityCounterBuffer(std::move(deepVisibilityCounterBuffer))
    , m_deepVisibilityOverflowCounterBuffer(std::move(deepVisibilityOverflowCounterBuffer))
    , m_slabResourceGroup(std::move(slabResourceGroup))
    , m_viewRasterInfoPublisher(std::string(resourceName))
    , m_patchVisibilityIndexBase(patchVisibilityIndexBase) {
}

ReyesDeepVisibilityRasterBindings ReyesDeepVisibilityRasterizationPass::Declare(org::PassBuilder& declaration)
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
            CLodIn::Material::MaterialData,
            CLod::Offsets,
            CLod::MeshMetadata,
            CLod::AssemblyTransforms,
            CLod::AssemblyBoneRemaps,
            CLod::AssemblyBoneRemapIndices,
            CLodIn::Material::EvalData,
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

    ReyesDeepVisibilityRasterBindings bindings{
        br::render::CLodPipelineService().DeclarePipeline(org::modules::ComputePipeline(L"Shaders/ClusterLOD/reyesPatchDeepVisibilityRaster.hlsl",
            L"ReyesPatchDeepVisibilityRasterCS", "CLod.ReyesPatchDeepVisibilityRaster.PSO",
            IsTerrainRvtTelemetryDebugEnabled()
                ? std::vector<org::modules::PipelineShaderDefine>{{L"TERRAIN_RVT_TELEMETRY", L"1"}}
                : std::vector<org::modules::PipelineShaderDefine>{})),
        br::render::CLodPipelineService().DeclareCommandSignature(org::modules::RawDispatchCommandSignature()),
        builder->ShaderResource(m_visibleClustersBuffer).View(), builder->ShaderResource(m_visibleClusterTransformIndicesBuffer).View(),
        builder->ShaderResource(m_diceQueueBuffer).View(), builder->ShaderResource(m_diceQueueCounterBuffer).View(),
        builder->ShaderResource(m_rasterWorkBuffer).View(), builder->ShaderResource(m_rasterWorkCounterBuffer).View(),
        builder->ShaderResource(m_tessTableConfigsBuffer).View(), builder->ShaderResource(m_tessTableVerticesBuffer).View(),
        builder->ShaderResource(m_tessTableTrianglesBuffer).View(), builder->IndirectArguments(m_indirectArgsBuffer),
        builder->UnorderedAccess(m_telemetryBuffer).View(),
        builder->UnorderedAccess(m_deepVisibilityNodesBuffer).View(), builder->UnorderedAccess(m_deepVisibilityCounterBuffer).View(),
        builder->UnorderedAccess(m_deepVisibilityOverflowCounterBuffer).View()};
    bindings.viewRasterInfoTable.layout = org::DeclaredTableLayout<CLodViewRasterInfo>(m_viewRasterInfos.size());
    bindings.viewRasterInfoTable.rows = m_viewRasterInfos.size();
    bindings.viewRasterInfoTable.routesVisibility = true;
    bindings.viewRasterInfoTable.visibilityCameras = ViewInputCameras();
    for (const auto& input : m_viewInputs) {
        builder->ShaderResource(input.visibility, org::SrvView{},
            bindings.viewRasterInfoTable.layout.Field(input.cameraIndex, &CLodViewRasterInfo::opaqueVisibilitySRVDescriptorIndex));
        builder->UnorderedAccess(input.headPointers, org::UavView{},
            bindings.viewRasterInfoTable.layout.Field(input.cameraIndex, &CLodViewRasterInfo::deepVisibilityHeadPointerUAVDescriptorIndex));
    }
    if (m_slabResourceGroup) {
        builder->ShaderResource(ResourceGroupResolver(m_slabResourceGroup));
    }
    bindings.patchVisibilityIndexBase = m_patchVisibilityIndexBase;
    return bindings;
}

void ReyesDeepVisibilityRasterizationPass::Update(const org::UpdateExecutionContext& executionContext)
{
    auto* updateContext = executionContext.hostData->Get<UpdateContext>();
    auto& context = *updateContext;

    const auto numViews = context.ViewCameraBufferSize();
    const auto views = CLodViews(context);
    std::vector<ViewInput> viewInputs;

    uint32_t maxViewWidth = 1u;
    uint32_t maxViewHeight = 1u;
    uint64_t totalViewPixels = 0u;

    for (const auto& viewInfo : views) {
        if (!viewInfo.visibility) {
            continue;
        }

        auto headPointers = viewInfo.deepVisibilityHeads;
        if (!headPointers) {
            continue;
        }

        maxViewWidth = std::max(maxViewWidth, headPointers->GetWidth());
        maxViewHeight = std::max(maxViewHeight, headPointers->GetHeight());
        totalViewPixels += static_cast<uint64_t>(headPointers->GetWidth()) *
            static_cast<uint64_t>(headPointers->GetHeight());
    }

    std::vector<CLodViewRasterInfo> rows(numViews);
    for (const auto& viewInfo : views) {
        if (!viewInfo.visibility) {
            continue;
        }

        const auto cameraIndex = viewInfo.cameraBufferIndex;
        if (cameraIndex >= rows.size()) {
            continue;
        }
        CLodViewRasterInfo info{};
        info.scissorMinX = 0u;
        info.scissorMinY = 0u;

        auto headPointers = viewInfo.deepVisibilityHeads;
        if (!headPointers) {
            rows[cameraIndex] = info;
            continue;
        }

        info.scissorMaxX = headPointers->GetWidth();
        info.scissorMaxY = headPointers->GetHeight();
        info.viewportScaleX = static_cast<float>(info.scissorMaxX) / static_cast<float>(maxViewWidth);
        info.viewportScaleY = static_cast<float>(info.scissorMaxY) / static_cast<float>(maxViewHeight);

        viewInputs.push_back({cameraIndex, viewInfo.visibility, std::move(headPointers)});
        rows[cameraIndex] = info;
    }

    const uint64_t maxNodes = totalViewPixels * kDeepVisibilityAverageFragmentsPerPixel;
    m_deepVisibilityNodeCapacity = std::max<uint32_t>(
        1u,
        static_cast<uint32_t>(std::min<uint64_t>(maxNodes, std::numeric_limits<uint32_t>::max())));
    if (m_deepVisibilityNodesBuffer) {
        m_deepVisibilityNodesBuffer->ResizeStructured(m_deepVisibilityNodeCapacity);
    }

    // The row count is part of the declaration. It grows in powers of two, so a new camera only rarely redeclares.
    rows.resize((std::max<size_t>)(16u, std::bit_ceil(rows.size())));
    // Only what the declaration depends on: the inputs and the row count. Row values (scissor, viewport scale) are
    // published each frame.
    m_declaredResourcesChanged = m_viewRasterInfos.size() != rows.size() || m_viewInputs != viewInputs;
    m_viewRasterInfos = std::move(rows);
    m_viewInputs = std::move(viewInputs);
}

std::vector<uint32_t> ReyesDeepVisibilityRasterizationPass::ViewInputCameras() const {
    std::vector<uint32_t> cameras;
    for (const auto& input : m_viewInputs) cameras.push_back(input.cameraIndex);
    std::sort(cameras.begin(), cameras.end());
    return cameras;
}

bool ReyesDeepVisibilityRasterizationPass::DeclaredResourcesChanged() const
{
    return m_declaredResourcesChanged;
}

ReyesDeepVisibilityRasterFrame ReyesDeepVisibilityRasterizationPass::Prepare(
    const ReyesDeepVisibilityRasterBindings& bindings, const org::PassPrepareContext& preparation) const
{
    ReyesDeepVisibilityRasterFrame frame{};
    // Through the bindings' declaration: a newer one may still be building on a worker (PreparesOnlyDeclaredWork).
    frame.viewRasterInfoTableIndex = bindings.viewRasterInfoTable.Publish(preparation, m_viewRasterInfoPublisher,
        std::span<const CLodViewRasterInfo>(m_viewRasterInfos), ViewInputCameras());
    frame.nodeCapacity = m_deepVisibilityNodeCapacity;
    return frame;
}

void ReyesDeepVisibilityRasterizationPass::Record(const ReyesDeepVisibilityRasterBindings& bindings,
    const ReyesDeepVisibilityRasterFrame& frame, org::PassRecordContext& recording) {
    org::modules::record::MiscConstants constants{};
    const auto srv = [&](const org::DeclaredViewToken& token) { return recording.Index(token); };
    const auto uav = [&](const org::DeclaredViewToken& token) { return recording.Index(token); };
    constants[CLOD_REYES_PATCH_RASTER_VISIBLE_CLUSTERS_DESCRIPTOR_INDEX] = srv(bindings.visible);
    constants[CLOD_REYES_PATCH_RASTER_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX] =
        srv(bindings.transforms);
    constants[CLOD_REYES_PATCH_RASTER_DICE_QUEUE_COUNTER_DESCRIPTOR_INDEX] = srv(bindings.diceCounter);
    constants[CLOD_REYES_PATCH_RASTER_WORK_BUFFER_DESCRIPTOR_INDEX] = srv(bindings.work);
    constants[CLOD_REYES_PATCH_RASTER_DICE_QUEUE_DESCRIPTOR_INDEX] = srv(bindings.diceQueue);
    constants[CLOD_REYES_PATCH_RASTER_VIEW_RASTER_INFO_DESCRIPTOR_INDEX] = frame.viewRasterInfoTableIndex;
    constants[CLOD_REYES_PATCH_RASTER_TELEMETRY_DESCRIPTOR_INDEX] = uav(bindings.telemetry);
    constants[CLOD_REYES_PATCH_RASTER_WORK_COUNTER_DESCRIPTOR_INDEX] = srv(bindings.workCounter);
    constants[CLOD_REYES_PATCH_RASTER_PATCH_INDEX_BASE] = bindings.patchVisibilityIndexBase;
    constants[CLOD_REYES_PATCH_RASTER_TESS_TABLE_CONFIGS_DESCRIPTOR_INDEX] = srv(bindings.tessConfigs);
    constants[CLOD_REYES_PATCH_RASTER_TESS_TABLE_VERTICES_DESCRIPTOR_INDEX] = srv(bindings.tessVertices);
    constants[CLOD_REYES_PATCH_RASTER_TESS_TABLE_TRIANGLES_DESCRIPTOR_INDEX] = srv(bindings.tessTriangles);
    constants[CLOD_REYES_DEEP_VISIBILITY_RASTER_NODE_BUFFER_DESCRIPTOR_INDEX] = uav(bindings.nodes);
    constants[CLOD_REYES_DEEP_VISIBILITY_RASTER_NODE_COUNTER_DESCRIPTOR_INDEX] = uav(bindings.nodeCounter);
    constants[CLOD_REYES_DEEP_VISIBILITY_RASTER_OVERFLOW_COUNTER_DESCRIPTOR_INDEX] = uav(bindings.overflowCounter);
    constants[CLOD_REYES_DEEP_VISIBILITY_RASTER_NODE_CAPACITY] = frame.nodeCapacity;
    org::modules::record::DispatchComputeIndirect(recording, bindings.pipeline, constants, bindings.commandSignature,
        bindings.indirectArgs);
}
