#pragma once

#include <algorithm>
#include <cstdint>

#include <ORGCORTAO/Cortao.h>

#include "BasicRenderer/Extensions/RenderContext.h"
#include "Runtime/Settings/SettingsManager.h"

// Screen-space ambient occlusion settings. enableGTAO stays the on/off switch (it follows GtaoTechnique in the recipe, the
// screen-space AO slot), and ambientOcclusionTechnique picks what fills that slot when the graph is built.
namespace br::ambient_occlusion {

enum class AmbientOcclusionTechnique : uint32_t {
    XeGTAO = 0,
    CORTAO = 1,
};

inline constexpr const char* TechniqueSettingName = "ambientOcclusionTechnique";
inline constexpr uint32_t TechniqueDefault = static_cast<uint32_t>(AmbientOcclusionTechnique::CORTAO);

// CORTAO (Plugins/CORTAO, docs/lighting.md "Ambient occlusion"). The sample count is a pipeline define, so changing it
// rebuilds the graph; the rest are read every frame. The presets and defaults are the module's.
inline constexpr const char* CortaoSampleCountSettingName = "cortaoSampleCount";
inline constexpr const char* CortaoRadiusSettingName = "cortaoRadius";
inline constexpr const char* CortaoScreenRadiusRatioSettingName = "cortaoScreenRadiusRatio";
inline constexpr const char* CortaoMipBiasSettingName = "cortaoMipBias";
inline constexpr const char* CortaoSlopeCompensationSettingName = "cortaoSlopeCompensation";
inline constexpr const char* CortaoBackfaceThresholdSettingName = "cortaoBackfaceThreshold";
inline constexpr const char* CortaoBackfaceBoostSettingName = "cortaoBackfaceBoost";
inline constexpr const char* CortaoFilterDepthSensitivitySettingName = "cortaoFilterDepthSensitivity";
inline constexpr const char* CortaoFilterNormalSensitivitySettingName = "cortaoFilterNormalSensitivity";

inline constexpr const auto& CortaoSampleCounts = org::cortao::kSampleCounts;
inline constexpr uint32_t CortaoSampleCountDefault = org::cortao::kDefaultSampleCount;
inline constexpr org::cortao::Parameters CortaoParameterDefaults{};

inline uint32_t ClampCortaoSampleCount(uint32_t requested) { return org::cortao::ClampSampleCount(requested); }

// CORTAO's tuning as the settings hold it (org::cortao::Options::parameters).
inline org::cortao::Parameters ReadCortaoParameters() {
    auto& settings = SettingsManager::GetInstance();
    const auto read = [&](const char* name) { return settings.getSettingGetter<float>(name)(); };
    org::cortao::Parameters parameters;
    parameters.radius = read(CortaoRadiusSettingName);
    parameters.screenRadiusRatio = read(CortaoScreenRadiusRatioSettingName);
    parameters.mipBias = read(CortaoMipBiasSettingName);
    parameters.slopeCompensation = read(CortaoSlopeCompensationSettingName);
    parameters.backfaceThreshold = read(CortaoBackfaceThresholdSettingName);
    parameters.backfaceBoost = read(CortaoBackfaceBoostSettingName);
    parameters.filterDepthSensitivity = read(CortaoFilterDepthSensitivitySettingName);
    parameters.filterNormalSensitivity = read(CortaoFilterNormalSensitivitySettingName);
    return parameters;
}

inline AmbientOcclusionTechnique ReadAmbientOcclusionTechnique() {
    const uint32_t value = SettingsManager::GetInstance().getSettingGetter<uint32_t>(TechniqueSettingName)();
    return value == static_cast<uint32_t>(AmbientOcclusionTechnique::XeGTAO) ? AmbientOcclusionTechnique::XeGTAO
                                                                            : AmbientOcclusionTechnique::CORTAO;
}

// What lighting reads, from the settings as a graph is built: off without enableGTAO.
inline ScreenSpaceAOMode ReadScreenSpaceAOMode() {
    if (!SettingsManager::GetInstance().getSettingGetter<bool>("enableGTAO")()) return ScreenSpaceAOMode::Off;
    return ReadAmbientOcclusionTechnique() == AmbientOcclusionTechnique::XeGTAO ? ScreenSpaceAOMode::XeGTAO : ScreenSpaceAOMode::CORTAO;
}

}
