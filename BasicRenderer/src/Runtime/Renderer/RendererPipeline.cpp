#include <BasicRenderer/Renderer.h>
#include <BasicRenderer/Pipeline/PipelineRecipe.h>
#include <spdlog/spdlog.h>
#include "Runtime/Settings/SettingsManager.h"
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include <exception>
#include <optional>
#include <utility>

bool Renderer::RequestPipelineReplacement(br::pipeline::PipelineRecipe recipe) {
    const auto validation = recipe.Validate();
    if (!validation.valid) {
        for (const auto& error : validation.errors) {
            spdlog::error("Renderer rejected pipeline replacement: {}", error);
        }
        return false;
    }

    std::scoped_lock lock(m_pipelineRecipeMutex);
    m_pendingPipelineRecipe = std::move(recipe);
    return true;
}

br::pipeline::PipelineRecipe Renderer::GetPipelineRecipeForMutation() const {
    std::scoped_lock lock(m_pipelineRecipeMutex);
    return m_pendingPipelineRecipe ? *m_pendingPipelineRecipe : m_pipelineRecipe;
}

void Renderer::ApplyPendingPipelineReplacement() {
    // A frame build in flight carries the last replacement, and m_pipelineRollbackRecipe is that build's way back. The next
    // replacement waits for its attach (ConsolidateFrameGraph).
    if (FrameBuildInFlight()) {
        return;
    }
    std::optional<br::pipeline::PipelineRecipe> pending;
    {
        std::scoped_lock lock(m_pipelineRecipeMutex);
        pending.swap(m_pendingPipelineRecipe);
    }
    if (!pending) {
        return;
    }

    m_pipelineRollbackRecipe = m_pipelineRecipe;
    m_pipelineRecipe = std::move(*pending);
    // Only the host epochs whose techniques or extensions changed (M4 step 5).
    RequestGraphRebuild("pipeline recipe replaced", RecipeChangeHostEpochs(*m_pipelineRollbackRecipe, m_pipelineRecipe));

    SyncPipelineTopologySettings();
}

void Renderer::SyncPipelineTopologySettings() {
    // The recipe is the truth for these settings; the observers skip their own recipe edits while this writes them.
    // Setters are change-checked, so a setting that already matches runs nothing.
    m_syncingPipelineTopologySettings = true;
    auto& settings = SettingsManager::GetInstance();
    settings.getSettingSetter<bool>("enableTerrainRvt")(
        m_pipelineRecipe.Contains<br::pipeline::TerrainRvtTechnique>());
    settings.getSettingSetter<bool>(CLodDisableReyesRasterizationSettingName)(
        m_pipelineRecipe.Options<br::pipeline::ClusterLodTechnique>().reyes == br::pipeline::ReyesMode::Disabled);
    settings.getSettingSetter<bool>("enableGTAO")(
        m_pipelineRecipe.Contains<br::pipeline::GtaoTechnique>());
    settings.getSettingSetter<bool>("enableClusteredLighting")(
        m_pipelineRecipe.Contains<br::pipeline::ClusteredLightingTechnique>());
    settings.getSettingSetter<bool>("enableBloom")(
        m_pipelineRecipe.Contains<br::pipeline::BloomTechnique>());
    settings.getSettingSetter<bool>("enableTerrainRegionMaterialEvaluation")(
        m_pipelineRecipe.Contains<br::pipeline::TerrainRegionMaterialEvaluationTechnique>());
    // Shadows and stochastic lighting describe the raster recipe: while path tracing replaces it, they keep its values (their
    // observers edit m_rasterRecipeBeforePathTracing), so switching back to raster keeps what was set in the meantime.
    if (!m_pipelineRecipe.Contains<br::pipeline::PathTracingTechnique>()) {
        settings.getSettingSetter<bool>("enableShadows")(
            m_pipelineRecipe.Contains<br::pipeline::ClusterLodShadowTechnique>());
        settings.getSettingSetter<bool>("enableStochasticLighting")(
            m_pipelineRecipe.Contains<br::pipeline::StochasticDirectLightingTechnique>());
    }
    settings.getSettingSetter<bool>("rayReconstructionGuidesAvailable")(
        m_pipelineRecipe.Contains<br::pipeline::PathTracingTechnique>());
    // The observers keep these mirrors, but are not registered yet when SetSettings calls this.
    m_gtaoEnabled = m_pipelineRecipe.Contains<br::pipeline::GtaoTechnique>();
    m_clusteredLighting = m_pipelineRecipe.Contains<br::pipeline::ClusteredLightingTechnique>();
    m_bloom = m_pipelineRecipe.Contains<br::pipeline::BloomTechnique>();
    m_syncingPipelineTopologySettings = false;
}

void Renderer::ConfirmPipelineReplacement() {
    // The raster recipe path tracing replaced is needed only until raster is back.
    if (!m_pipelineRecipe.Contains<br::pipeline::PathTracingTechnique>()) {
        m_rasterRecipeBeforePathTracing.reset();
    }
}

void Renderer::HandlePipelineReplacementFailure(const std::exception& error) {
    spdlog::error("Renderer pipeline replacement failed: {}", error.what());
    if (m_pipelineReplacementDebugBreakHandler) {
        m_pipelineReplacementDebugBreakHandler();
    }
    if (!m_pipelineRollbackRecipe) {
        throw;
    }

    m_pipelineRecipe = std::move(*m_pipelineRollbackRecipe);
    m_pipelineRollbackRecipe.reset();
    RequestGraphRebuild("pipeline recipe rolled back");
    SyncPipelineTopologySettings();
    // Switching path tracing on or off is what failed: go back to the mode the restored recipe is in.
    const bool pathTraced = m_pipelineRecipe.Contains<br::pipeline::PathTracingTechnique>();
    if (pathTraced != m_pathTracing) {
        m_syncingPipelineTopologySettings = true;
        m_pathTracing = pathTraced;
        if (!pathTraced) {
            m_rasterRecipeBeforePathTracing.reset();
        }
        SettingsManager::GetInstance().getSettingSetter<bool>("enablePathTracing")(pathTraced);
        SelectPathTracingUpscaler(pathTraced);
        m_syncingPipelineTopologySettings = false;
    }
}

