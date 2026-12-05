#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "Interfaces/IDynamicDeclaredResources.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <BasicRenderer/Pipeline/PipelineDesc.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }

struct DeepVisibilityResolveBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken headPointers, nodes, counter, overflow, visibleClusters, stats;
    org::DeclaredViewToken diceQueue, tessConfigs, tessVertices, tessTriangles;
    uint32_t patchIndexBase = 0, width = 0, height = 0;
    bool ready = false, shadows = false, punctualLights = false;
    bool hasDiceQueue = false, hasTessTables = false;
    bool useNormalMaps = false;
    float terrainNormalBlend = 0, terrainNormalMipBias = 0, objectNormalMapBlend = 0;
};
struct DeepVisibilityResolveFrame {
    bool ready = false;
};

class DeepVisibilityResolvePass final : public org::TypedRenderGraphPass<DeepVisibilityResolvePass,
    DeepVisibilityResolveFrame, DeepVisibilityResolveBindings>, public org::IDynamicDeclaredResources {
public:
    DeepVisibilityResolvePass(
        std::shared_ptr<org::Buffer> visibleClustersBuffer,
        std::shared_ptr<org::Buffer> reyesDiceQueueBuffer,
        std::shared_ptr<org::Buffer> reyesTessTableConfigsBuffer,
        std::shared_ptr<org::Buffer> reyesTessTableVerticesBuffer,
        std::shared_ptr<org::Buffer> reyesTessTableTrianglesBuffer,
        std::shared_ptr<org::Buffer> deepVisibilityNodesBuffer,
        std::shared_ptr<org::Buffer> deepVisibilityCounterBuffer,
        std::shared_ptr<org::Buffer> deepVisibilityOverflowCounterBuffer,
        std::shared_ptr<org::Buffer> deepVisibilityStatsBuffer,
        uint32_t patchVisibilityIndexBase);

    DeepVisibilityResolveBindings Declare(org::PassBuilder& builder);
    void Initialize();
    void Update(const org::UpdateExecutionContext& executionContext) override;
    bool DeclaredResourcesChanged() const override;
    // A head-pointer texture recreated on resize takes the old one's place: a rebind, not a new declaration.
    bool RebindsConcreteResources() const noexcept override { return true; }
    bool PreparesOnlyDeclaredWork() const noexcept override { return false; } // Required with RebindsConcreteResources.
    DeepVisibilityResolveFrame Prepare(const DeepVisibilityResolveBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const DeepVisibilityResolveBindings& bindings, const DeepVisibilityResolveFrame& frame,
        org::PassRecordContext& context);

private:
    std::shared_ptr<org::Buffer> m_visibleClustersBuffer;
    std::shared_ptr<org::Buffer> m_reyesDiceQueueBuffer;
    std::shared_ptr<org::Buffer> m_reyesTessTableConfigsBuffer;
    std::shared_ptr<org::Buffer> m_reyesTessTableVerticesBuffer;
    std::shared_ptr<org::Buffer> m_reyesTessTableTrianglesBuffer;
    std::shared_ptr<org::Buffer> m_deepVisibilityNodesBuffer;
    std::shared_ptr<org::Buffer> m_deepVisibilityCounterBuffer;
    std::shared_ptr<org::Buffer> m_deepVisibilityOverflowCounterBuffer;
    std::shared_ptr<org::Buffer> m_deepVisibilityStatsBuffer;
    uint32_t m_patchVisibilityIndexBase = 0u;
    std::shared_ptr<org::PixelBuffer> m_primaryHeadPointerTexture;

    org::PixelBuffer* m_pHDRTarget = nullptr;
    bool m_declaredResourcesChanged = true;

    std::function<bool()> m_getPunctualLightingEnabled;
    std::function<bool()> m_getShadowsEnabled;
    uint32_t m_renderWidth = 0, m_renderHeight = 0, m_globalPsoFlags = 0;
};
