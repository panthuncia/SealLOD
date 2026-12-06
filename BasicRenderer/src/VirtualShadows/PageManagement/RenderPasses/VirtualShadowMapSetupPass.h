#pragma once

#include <VSM/VsmServices.h>
#include <VSM/VsmTypes.h>
#include <VSM/VsmFrame.h>

#include <array>
#include <cstdint>
#include <memory>

#include <DirectXMath.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <ORGModuleServices/Modules/RecordHelpers.h>

namespace org { class Buffer; }
namespace org { class PixelBuffer; }
namespace vsm { class WriterRegistry; }

struct VirtualShadowMapSetupBindings {
    org::modules::ModulePipeline pipeline;
    org::DeclaredViewToken pageTable, pageMetadata, allocationCount, dirtyFlags;
    org::DeclaredViewToken clipmapInfo, markClipmapData, stats, runtimeState, fallbackCandidateCount;
};
struct VirtualShadowMapSetupFrame {
    uint32_t pageTableResolution = 0;
    uint32_t sliceCount = 0; // CLodVirtualShadowActiveSliceCount() when prepared
    uint32_t packedConfig0 = 0, packedConfig1 = 0;
    uint32_t packedFlags = 0;
    float autoBiasScale = 0.0f;
};

class VirtualShadowMapSetupPass final : public org::TypedRenderGraphPass<VirtualShadowMapSetupPass,
    VirtualShadowMapSetupFrame, VirtualShadowMapSetupBindings> {
public:
    VirtualShadowMapSetupPass(
        vsm::Services services,
        // The VSM's state: this pass publishes or reads its frame counters.
        std::shared_ptr<vsm::State> state,
        std::shared_ptr<org::PixelBuffer> pageTableTexture,
        std::shared_ptr<org::Buffer> pageMetadataBuffer,
        std::shared_ptr<org::Buffer> allocationCountBuffer,
        std::shared_ptr<org::Buffer> dirtyPageFlagsBuffer,
        std::shared_ptr<org::Buffer> clipmapInfoBuffer,
        std::shared_ptr<org::Buffer> markClipmapDataBuffer,
        std::shared_ptr<org::Buffer> compactMainCameraBuffer,
        std::shared_ptr<org::Buffer> compactShadowCameraBuffer,
        std::shared_ptr<org::Buffer> statsBuffer,
        std::shared_ptr<org::Buffer> runtimeStateBuffer,
        std::shared_ptr<org::Buffer> fallbackCandidateCountBuffer,
        // Cleared here each frame; writers set it when they could not draw everything.
        std::shared_ptr<org::Buffer> writersIncompleteBuffer,
        std::shared_ptr<vsm::WriterRegistry> virtualShadowCasters,
        // The host's frame: the primary camera, the shadow lights and their views.
        std::shared_ptr<const vsm::IFrameSource> frameSource,
        bool forceResetResources);

    VirtualShadowMapSetupBindings Declare(org::PassBuilder& builder);
    void Initialize();
    void Update(const org::UpdateExecutionContext& executionContext) override;
    VirtualShadowMapSetupFrame Prepare(const VirtualShadowMapSetupBindings&,
        const org::PassPrepareContext& preparation) const;
    static void Record(const VirtualShadowMapSetupBindings&,
        const VirtualShadowMapSetupFrame&, org::PassRecordContext&);
    void ShutdownPass();

private:
    vsm::Services m_services;
    std::shared_ptr<vsm::State> m_state;
    std::shared_ptr<org::PixelBuffer> m_pageTableTexture;
    std::shared_ptr<org::Buffer> m_pageMetadataBuffer;
    std::shared_ptr<org::Buffer> m_allocationCountBuffer;
    std::shared_ptr<org::Buffer> m_dirtyPageFlagsBuffer;
    std::shared_ptr<org::Buffer> m_clipmapInfoBuffer;
    std::shared_ptr<org::Buffer> m_markClipmapDataBuffer;
    std::shared_ptr<org::Buffer> m_compactMainCameraBuffer;
    std::shared_ptr<org::Buffer> m_compactShadowCameraBuffer;
    std::shared_ptr<org::Buffer> m_statsBuffer;
    std::shared_ptr<org::Buffer> m_runtimeStateBuffer;
    std::shared_ptr<org::Buffer> m_fallbackCandidateCountBuffer;
    std::shared_ptr<org::Buffer> m_writersIncompleteBuffer;
    std::shared_ptr<const vsm::IFrameSource> m_frameSource;
    std::shared_ptr<vsm::WriterRegistry> m_virtualShadowCasters;
    bool m_forceResetResources = false;
    bool m_resetResources = false;
    bool m_resetReasonForced = false;
    bool m_resetReasonNoPreviousState = false;
    bool m_resetReasonStructureMismatch = false;
    bool m_resetReasonLightDirectionChanged = false;
    bool m_feedbackRecoveryRefresh = false;

    // Temporal setup state belongs to this graph generation. Keeping it on the
    // pass prevents a newly built graph from mutating history still selected by
    // an older retained generation.
    std::array<CLodVirtualShadowClipmapInfo, CLodVirtualShadowMaxSupportedClipmapCount>
        m_previousClipmapInfos{};
    std::array<int64_t, CLodVirtualShadowMaxSupportedClipmapCount>
        m_previousClipmapPageOffsetX{};
    std::array<int64_t, CLodVirtualShadowMaxSupportedClipmapCount>
        m_previousClipmapPageOffsetY{};
    DirectX::XMFLOAT3 m_previousDirectionalLightDirection{};
    DirectX::XMUINT2 m_previousRenderResolution{};
    uint32_t m_pendingRenderResolutionResetFrames = 0u;
    bool m_previousClipmapInfosValid = false;
    bool m_previousDirectionalLightDirectionValid = false;
    bool m_previousRenderResolutionValid = false;
    bool m_previousMarkCameraValid = false;
    bool m_warnedViewRowOverflow = false;
    // What each local light face rendered last frame. A face whose light or camera changed has its slices invalidated.
    struct LocalFaceState {
        bool valid = false;
        uint32_t lightIndex = 0;
        bool dynamicSkinned = false;
        DirectX::XMFLOAT4X4 viewProjection{};
        // Frames since the face's light last moved; UINT32_MAX for one that has not moved since it got the face.
        uint32_t framesSinceMoved = UINT32_MAX;
    };
    std::array<LocalFaceState, CLodVirtualShadowMaxLocalFaceCount> m_previousLocalFaces{};
};
