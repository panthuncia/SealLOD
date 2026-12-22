#include <BasicRenderer/Extensions/SettingAccess.h>

#include <BasicRenderer/Pipeline/CLodOptions.h>
#include <BasicRenderer/Pipeline/UpscalingTypes.h>
#include <OpenRenderGraph/OpenRenderGraph.h>

#include "Runtime/Settings/SettingsManager.h"

#include <cstdlib>
#include <mutex>
#include <sstream>
#include <unordered_set>
#if __has_include(<stacktrace>)
#include <stacktrace>
#endif
#include <spdlog/spdlog.h>

void br::settings_detail::ReportLiveBuildRead(std::size_t snapshotIndex)
{
    static const bool enabled = [] {
        const char* value = std::getenv("BASICRENDERER_CHECK_BUILD_SETTINGS");
        return value && value[0] == '1';
    }();
    if (!enabled) return;
    static std::mutex mutex;
    static std::unordered_set<std::size_t> reported;
    {
        std::scoped_lock lock(mutex);
        if (!reported.insert(snapshotIndex).second) return;
    }
    std::string trace = "(no <stacktrace> support in this build)";
#if defined(__cpp_lib_stacktrace) && (__cpp_lib_stacktrace >= 202011L)
    try {
        std::ostringstream stream;
        stream << std::stacktrace::current(1, 24);
        trace = stream.str();
    } catch (...) {
        trace = "(stacktrace capture failed)";
    }
#endif
    spdlog::error("Setting '{}' read live on the frame-graph build thread:\n{}",
        SettingsManager::GetInstance().nameOfSnapshotIndex(snapshotIndex), trace);
}

namespace br::extensions {

float ReadFloatSetting(const std::string& name)
{
    return SettingsManager::GetInstance().getSettingGetter<float>(name)();
}

bool ReadBoolSetting(const std::string& name)
{
    return SettingsManager::GetInstance().getSettingGetter<bool>(name)();
}

std::uint32_t ReadUnsignedSetting(const std::string& name)
{
    return SettingsManager::GetInstance().getSettingGetter<std::uint32_t>(name)();
}

SettingValueType GetSettingValueType(const std::string& name)
{
    const std::type_info* type = SettingsManager::GetInstance().tryGetSettingType(name);
    if (!type) return SettingValueType::Missing;
    if (*type == typeid(bool)) return SettingValueType::Bool;
    if (*type == typeid(float)) return SettingValueType::Float;
    if (*type == typeid(std::uint32_t)) return SettingValueType::UInt32;
    if (*type == typeid(std::int32_t)) return SettingValueType::Int32;
    if (*type == typeid(std::uint8_t)) return SettingValueType::UInt8;
    return SettingValueType::Other;
}

std::vector<std::string> ListSettingNames()
{
    return SettingsManager::GetInstance().listSettingNames();
}

std::string DescribeSettingType(const std::string& name)
{
    ISetting* setting = SettingsManager::GetInstance().tryGetSetting(name);
    return setting ? setting->typeName() : std::string();
}

SettingValue ReadSettingValue(const std::string& name)
{
    ISetting* setting = SettingsManager::GetInstance().tryGetSetting(name);
    if (!setting) throw std::runtime_error("no setting named '" + name + "'");
    return setting->readValue();
}

bool WriteSettingValue(const std::string& name, const SettingValue& value)
{
    if (!SettingsManager::GetInstance().tryGetSetting(name)) throw std::runtime_error("no setting named '" + name + "'");
    try {
        return SettingsManager::GetInstance().writeSettingValue(name, value);
    } catch (const std::runtime_error& error) {
        throw std::runtime_error("setting '" + name + "': " + error.what());
    }
}

template <> std::function<bool()> MakeSettingGetter<bool>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingGetter<bool>(name);
}

template <> std::function<float()> MakeSettingGetter<float>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingGetter<float>(name);
}

template <> std::function<std::uint32_t()> MakeSettingGetter<std::uint32_t>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingGetter<std::uint32_t>(name);
}

template <> std::function<std::uint8_t()> MakeSettingGetter<std::uint8_t>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingGetter<std::uint8_t>(name);
}

template <> std::function<std::int32_t()> MakeSettingGetter<std::int32_t>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingGetter<std::int32_t>(name);
}

template <> std::function<org::clod::CLodVSMRasterMode()> MakeSettingGetter<org::clod::CLodVSMRasterMode>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingGetter<org::clod::CLodVSMRasterMode>(name);
}

template <> std::function<org::clod::CLodSoftwareRasterMode()> MakeSettingGetter<org::clod::CLodSoftwareRasterMode>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingGetter<org::clod::CLodSoftwareRasterMode>(name);
}

template <> std::function<org::clod::CLodCullingBackend()> MakeSettingGetter<org::clod::CLodCullingBackend>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingGetter<org::clod::CLodCullingBackend>(name);
}

template <> std::function<org::clod::CLodTransparencyMode()> MakeSettingGetter<org::clod::CLodTransparencyMode>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingGetter<org::clod::CLodTransparencyMode>(name);
}

template <> std::function<void(bool)> MakeSettingSetter<bool>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<bool>(name);
}

template <> std::function<void(float)> MakeSettingSetter<float>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<float>(name);
}

template <> std::function<void(std::uint32_t)> MakeSettingSetter<std::uint32_t>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<std::uint32_t>(name);
}

template <> std::function<void(std::int32_t)> MakeSettingSetter<std::int32_t>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<std::int32_t>(name);
}

template <> std::function<void(std::uint8_t)> MakeSettingSetter<std::uint8_t>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<std::uint8_t>(name);
}

template <> std::function<void(org::AutoAliasMode)> MakeSettingSetter<org::AutoAliasMode>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<org::AutoAliasMode>(name);
}

template <> std::function<void(UpscaleQualityMode)> MakeSettingSetter<UpscaleQualityMode>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<UpscaleQualityMode>(name);
}

template <> std::function<void(org::clod::CLodVSMRasterMode)> MakeSettingSetter<org::clod::CLodVSMRasterMode>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<org::clod::CLodVSMRasterMode>(name);
}

template <> std::function<void(org::clod::CLodCullingBackend)> MakeSettingSetter<org::clod::CLodCullingBackend>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<org::clod::CLodCullingBackend>(name);
}

template <> std::function<void(org::clod::CLodSoftwareRasterMode)> MakeSettingSetter<org::clod::CLodSoftwareRasterMode>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<org::clod::CLodSoftwareRasterMode>(name);
}

template <> std::function<void(org::clod::CLodTransparencyMode)> MakeSettingSetter<org::clod::CLodTransparencyMode>(const std::string& name)
{
	return SettingsManager::GetInstance().getSettingSetter<org::clod::CLodTransparencyMode>(name);
}

} // namespace br::extensions
