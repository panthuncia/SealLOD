#include <BasicRenderer/Renderer.h>
#include <BasicRenderer/Pipeline/PipelineRecipe.h>
#include <spdlog/spdlog.h>
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Runtime/Settings/RendererSettingsHelpers.h"
#include <exception>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
template<typename TTechnique>
bool HasTechnique(const br::pipeline::PipelineRecipe& recipe) {
    return recipe.Contains<TTechnique>();
}

template<typename TTechnique>
void SwitchTechnique(br::pipeline::PipelineRecipe& recipe, bool on) {
    if (on) recipe.AddInOrder<TTechnique>();
    else recipe.Remove<TTechnique>();
}

void SwitchShadows(br::pipeline::PipelineRecipe& recipe, bool on) {
    if (on) recipe.AddInOrder<br::pipeline::ClusterLodShadowTechnique>(recipe.Options<br::pipeline::ClusterLodTechnique>());
    else recipe.Remove<br::pipeline::ClusterLodShadowTechnique>();
}

bool ReyesDisabled(const br::pipeline::PipelineRecipe& recipe) {
    return recipe.Options<br::pipeline::ClusterLodTechnique>().reyes == br::pipeline::ReyesMode::Disabled;
}

void DisableReyes(br::pipeline::PipelineRecipe& recipe, bool disable) {
    auto options = recipe.Options<br::pipeline::ClusterLodTechnique>();
    options.reyes = disable ? br::pipeline::ReyesMode::Disabled : br::pipeline::ReyesMode::Enabled;
    recipe.Configure<br::pipeline::ClusterLodTechnique>(options);
    if (recipe.Contains<br::pipeline::ClusterLodAlphaTechnique>()) recipe.Configure<br::pipeline::ClusterLodAlphaTechnique>(options);
    if (recipe.Contains<br::pipeline::ClusterLodShadowTechnique>()) recipe.Configure<br::pipeline::ClusterLodShadowTechnique>(options);
}
}

std::span<const Renderer::RecipeSetting> Renderer::RecipeSettings() {
    using namespace br::pipeline;
    static const RecipeSetting settings[] = {
        { "enableShadows", false, &HasTechnique<ClusterLodShadowTechnique>, &SwitchShadows },
        { "enableStochasticLighting", false, &HasTechnique<StochasticDirectLightingTechnique>, &SwitchTechnique<StochasticDirectLightingTechnique> },
        { "enableClusteredLighting", false, &HasTechnique<ClusteredLightingTechnique>, &SwitchTechnique<ClusteredLightingTechnique> },
        { "enableGTAO", false, &HasTechnique<GtaoTechnique>, &SwitchTechnique<GtaoTechnique> },
        { org::clod::CLodDisableReyesRasterizationSettingName, false, &ReyesDisabled, &DisableReyes },
        { "enableTerrainRvt", true, &HasTechnique<TerrainRvtTechnique>, &SwitchTechnique<TerrainRvtTechnique> },
        { "enableBloom", true, &HasTechnique<BloomTechnique>, &SwitchTechnique<BloomTechnique> },
    };
    return settings;
}

bool Renderer::WriteRecipeSetting(const RecipeSetting& setting, bool value, std::vector<std::string>& errors) {
    const auto edit = [&](br::pipeline::PipelineRecipe& recipe) {
        if (setting.read(recipe) == value) return false;
        setting.write(recipe, value);
        // Refused like an invalid recipe, so the setting goes back.
        for (auto& reason : br::pipeline::DropUnsupportedTechniques(recipe, DeviceManager::GetInstance().GetBackend()))
            errors.push_back(std::move(reason));
        for (auto& error : recipe.Validate().errors) errors.push_back(std::move(error));
        return true;
    };
    auto next = GetPipelineRecipeForMutation();
    const bool describesNext = setting.pathTraced || !next.Contains<br::pipeline::PathTracingTechnique>();
    const bool nextChanged = describesNext && edit(next);
    // Also once raster is on its way back: if that switch fails, path tracing goes on and this is again what waits.
    auto raster = m_rasterRecipeBeforePathTracing;
    const bool rasterChanged = raster && edit(*raster);
    if (!errors.empty()) return false;
    if (rasterChanged) m_rasterRecipeBeforePathTracing = std::move(raster);
    return !nextChanged || RequestPipelineReplacement(std::move(next));
}

void Renderer::OnRecipeSettingChanged(const RecipeSetting& setting, bool value) {
    if (m_syncingPipelineTopologySettings) return;
    std::vector<std::string> errors;
    if (WriteRecipeSetting(setting, value, errors)) return;
    // Another change of this frame may make it valid (clustered lighting off, then stochastic lighting, which needs it), so it is
    // tried again before the frame's replacement applies. Refused for good, the setting goes back to the recipe's value.
    m_preFrameDeferredFunctions.defer([this, &setting] {
        auto& settings = SettingsManager::GetInstance();
        const bool wanted = settings.getSettingGetter<bool>(setting.name)();
        std::vector<std::string> reasons;
        if (WriteRecipeSetting(setting, wanted, reasons)) return;
        for (const auto& reason : reasons) spdlog::error("Renderer refused {} = {}: {}", setting.name, wanted, reason);
        const auto next = GetPipelineRecipeForMutation();
        const bool inRaster = !setting.pathTraced && next.Contains<br::pipeline::PathTracingTechnique>() && m_rasterRecipeBeforePathTracing;
        m_syncingPipelineTopologySettings = true;
        settings.getSettingSetter<bool>(setting.name)(setting.read(inRaster ? *m_rasterRecipeBeforePathTracing : next));
        m_syncingPipelineTopologySettings = false;
    });
}

bool Renderer::RequestPipelineReplacement(br::pipeline::PipelineRecipe recipe) {
    for (const auto& reason : br::pipeline::DropUnsupportedTechniques(recipe, DeviceManager::GetInstance().GetBackend()))
        spdlog::warn("Renderer pipeline replacement: {}; rendering without it.", reason);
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
    const bool pathTraced = m_pipelineRecipe.Contains<br::pipeline::PathTracingTechnique>();
    for (const auto& setting : RecipeSettings()) {
        if (pathTraced && !setting.pathTraced) continue;
        const bool value = setting.read(m_pipelineRecipe);
        settings.getSettingSetter<bool>(setting.name)(value);
        // After a rollback the raster recipe that waits can still have the value that failed.
        if (pathTraced && m_rasterRecipeBeforePathTracing && setting.read(*m_rasterRecipeBeforePathTracing) != value)
            setting.write(*m_rasterRecipeBeforePathTracing, value);
    }
    settings.getSettingSetter<bool>("rayReconstructionGuidesAvailable")(pathTraced);
    m_clusteredLighting = m_pipelineRecipe.Contains<br::pipeline::ClusteredLightingTechnique>();
    m_syncingPipelineTopologySettings = false;
}

void Renderer::TakeRecipeSettings(SettingsSnapshot& settings, const br::pipeline::PipelineRecipe& recipe) {
    const bool pathTraced = recipe.Contains<br::pipeline::PathTracingTechnique>();
    for (const auto& setting : RecipeSettings()) {
        if (pathTraced && !setting.pathTraced) continue;
        SettingsManager::GetInstance().OverrideInSnapshot(settings, setting.name, setting.read(recipe));
    }
}

void Renderer::ConfirmPipelineReplacement() {
    // The raster recipe path tracing replaced is needed only until raster is back, unless path tracing was asked for again
    // while raster was being built: then it is that switch's.
    if (!m_pathTracing && !m_pipelineRecipe.Contains<br::pipeline::PathTracingTechnique>()) {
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
    {
        // A replacement made from the recipe that failed, of the other mode, goes with it.
        std::scoped_lock lock(m_pipelineRecipeMutex);
        if (m_pendingPipelineRecipe && m_pendingPipelineRecipe->Contains<br::pipeline::PathTracingTechnique>()
                != m_pipelineRecipe.Contains<br::pipeline::PathTracingTechnique>())
            m_pendingPipelineRecipe.reset();
    }
    RequestGraphRebuild("pipeline recipe rolled back");
    SyncPipelineTopologySettings();
    // Switching path tracing on or off is what failed: go back to the mode the restored recipe is in.
    SyncPathTracingMode();
}

void Renderer::SyncPathTracingMode() {
    const bool pathTraced = m_pipelineRecipe.Contains<br::pipeline::PathTracingTechnique>();
    if (pathTraced == m_pathTracing) return;
    m_syncingPipelineTopologySettings = true;
    m_pathTracing = pathTraced;
    if (!pathTraced) {
        m_rasterRecipeBeforePathTracing.reset();
    }
    SettingsManager::GetInstance().getSettingSetter<bool>("enablePathTracing")(pathTraced);
    SelectPathTracingUpscaler(pathTraced);
    m_syncingPipelineTopologySettings = false;
}

