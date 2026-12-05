#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

// Kept for files that reached these through this header before the culling body moved to CLodCullingWorkloads.cpp.
#include <spdlog/spdlog.h>
#include <BasicTelemetry/Telemetry.h>

#include "Scene/Views/ViewManager.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include "Scene/Objects/IndirectStateArtifacts.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Pipeline/RenderPhase.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodSceneInput.h"
#include "VirtualGeometry/Integration/BrCLodSceneInputs.h"

namespace br::render {

// Shared, owned input for both hierarchical culling encoders. Building this
// list is preparation work: recording workers never enumerate ViewManager or
// consult a live publication source.
using PreparedCullingWorkload = clod::CLodCullingWorkload;

// BasicRenderer's entry point (SARP calls it): CLod's culling preparation over the prepared views and the published
// renderer state's indirect workloads.
inline std::vector<PreparedCullingWorkload> PrepareCullingWorkloads(
    std::span<const PreparedViewFrameData> views,
    const std::shared_ptr<const PublishedRendererState>& rendererState,
    const RenderPhase& renderPhase,
    bool clodOnlyWorkloads,
    bool useShadowCascadeViews,
    CLodRasterOutputKind rasterOutputKind,
    uint32_t threadsPerGroup,
    std::string_view diagnosticName) {
    const auto inputs = MakeCLodViewInputs(views);
    const auto scene = rendererState ? std::make_unique<BrCLodSceneSource>(rendererState) : std::unique_ptr<BrCLodSceneSource>{};
    return clod::PrepareCLodCullingWorkloads(inputs, scene.get(), renderPhase, clodOnlyWorkloads, useShadowCascadeViews,
        rasterOutputKind, threadsPerGroup, diagnosticName);
}

} // namespace br::render
