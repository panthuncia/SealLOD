#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <rhi.h>

#include "Runtime/Settings/SettingsManager.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include <BasicRenderer/Diagnostics/OutputTypes.h>
#include "BasicRenderer/Scene/SceneIngestionServices.h"

inline br::render::SceneIngestionConfiguration CaptureSceneIngestionConfiguration()
{
    auto& settings = SettingsManager::GetInstance();
    br::render::SceneIngestionConfiguration result{};
    result.renderResolution = settings.getSettingGetter<DirectX::XMUINT2>("renderResolution")();
    result.outputResolution = settings.getSettingGetter<DirectX::XMUINT2>("outputResolution")();
    result.shadowResolution = settings.getSettingGetter<uint16_t>("shadowResolution")();
    result.directionalCascadeCount = settings.getSettingGetter<uint8_t>("numDirectionalLightCascades")();
    result.maxShadowDistance = settings.getSettingGetter<float>("maxShadowDistance")();
    result.directionalShadowDistanceLowerBound =
        settings.getSettingGetter<float>("directionalShadowDistanceLowerBound")();
    result.directionalShadowSceneExtent =
        settings.getSettingGetter<float>("directionalShadowSceneExtent")();
    result.primaryCameraUsesOutputHeight =
        settings.getSettingGetter<org::clod::CLodLodHeightMode>(org::clod::CLodLodHeightModeSettingName)() ==
        org::clod::CLodLodHeightMode::OutputHeight;
    return result;
}

inline uint32_t PrimaryCameraLodHeight(const br::render::SceneIngestionConfiguration& configuration)
{
    return configuration.primaryCameraUsesOutputHeight && configuration.outputResolution.y != 0u
        ? configuration.outputResolution.y : configuration.renderResolution.y;
}

inline bool OutputTypeRequiresRenderGraphRebuild(unsigned int outputType)
{
    return outputType == static_cast<unsigned int>(OutputType::SKELETONS);
}

void SyncOpenRenderGraphSettings(uint8_t numFramesInFlight);

inline void ProbeGraphicsCommandListCreation(rhi::Device device, std::string_view phase) {
    (void)device;
    (void)phase;
}

namespace br::runtime::renderer_settings {
// Environment switches. Each reader reads the variable when called; callers that read once keep the value in a static.
// An environment variable's value; nullopt when it is unset.
inline std::optional<std::string> ReadEnvironmentString(const char* name) {
    char* value = nullptr;
    size_t valueSize = 0;
    if (_dupenv_s(&value, &valueSize, name) != 0 || value == nullptr) return std::nullopt;
    std::string result(value);
    std::free(value);
    return result;
}

// Whether an environment variable is set to turn something on: "1" (or any value starting with '1'), "true", "yes", "on" (any
// case). Unset: false.
inline bool ReadTruthyEnvironmentFlag(const char* name) {
    const auto value = ReadEnvironmentString(name);
    if (!value) return false;
    const char* text = value->c_str();
    return text[0] == '1' || _stricmp(text, "true") == 0 || _stricmp(text, "yes") == 0 || _stricmp(text, "on") == 0;
}

// Whether an environment variable is set to turn something off: "0" (or any value starting with '0'), "false", "no", "off"
// (any case). Unset: false.
inline bool ReadFalsyEnvironmentFlag(const char* name) {
    const auto value = ReadEnvironmentString(name);
    if (!value) return false;
    const char* text = value->c_str();
    return text[0] == '0' || _stricmp(text, "false") == 0 || _stricmp(text, "no") == 0 || _stricmp(text, "off") == 0;
}

// An environment variable's decimal value (its leading digits, as strtoull reads them: 0 for none); nullopt when it is unset.
inline std::optional<uint64_t> ReadEnvironmentUnsigned(const char* name) {
    const auto value = ReadEnvironmentString(name);
    if (!value) return std::nullopt;
    return std::strtoull(value->c_str(), nullptr, 10);
}

// SARP_CLOD_VSM_FRAME_TELEMETRY=<csv path>: every frame's VSM page and receiver
// counters, one CSV row per frame. Empty when unset.
inline const std::string& CLodVirtualShadowFrameTelemetryPath() {
    static const std::string path = [] {
        std::string result;
        char* value = nullptr;
        size_t valueSize = 0;
        if (_dupenv_s(&value, &valueSize, "SARP_CLOD_VSM_FRAME_TELEMETRY") == 0 && value != nullptr) {
            result = value;
            std::free(value);
        }
        return result;
    }();
    return path;
}

inline bool IsStreamlineDisabledByEnvironment() {
    char* value = nullptr;
    size_t len = 0;
    if (_dupenv_s(&value, &len, "BASICRENDERER_DISABLE_STREAMLINE") != 0 || value == nullptr) return false;
    const bool disabled = value[0] == '1' || value[0] == 't' || value[0] == 'T' || value[0] == 'y' || value[0] == 'Y';
    std::free(value);
    return disabled;
}

inline bool IsDirectStorageDisabledByEnvironment() {
    char* value = nullptr;
    size_t len = 0;
    if (_dupenv_s(&value, &len, "BASICRENDERER_DISABLE_DIRECTSTORAGE") != 0 || value == nullptr) return false;
    const bool disabled = value[0] == '1' || value[0] == 't' || value[0] == 'T' || value[0] == 'y' || value[0] == 'Y';
    std::free(value);
    return disabled;
}

inline bool DefaultEnableReShapeForBuild() {
#if BASICRHI_ENABLE_RESHAPE
    return true;
#else
    return false;
#endif
}
}
