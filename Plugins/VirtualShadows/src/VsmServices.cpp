#include "VSM/VsmServices.h"

#include "VSM/VsmLayout.h"
#include "VSM/VsmSettingNames.h"

#include <stdexcept>
#include <variant>

#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/SettingsService.h>
#include <ORGModuleServices/Modules/TelemetryService.h>

namespace vsm {

Services Services::FromHost(org::modules::IModuleHost& host)
{
    Services services;
    services.pipelines = host.GetService<org::modules::IModulePipelineService>();
    services.settings = host.GetService<org::modules::ISettingsService>();
    services.telemetry = host.GetService<org::modules::ITelemetryService>();
    if (!services.pipelines) {
        throw std::invalid_argument("The virtual shadow map needs a host with a pipeline service (org.modules.pipelines)");
    }
    return services;
}

std::optional<bool> Services::TryGetBool(std::string_view id) const
{
    if (!settings) return std::nullopt;
    const auto value = settings->GetSetting(id);
    if (!value) return std::nullopt;
    if (const auto* b = std::get_if<bool>(&*value)) return *b;
    return std::nullopt;
}

std::optional<int64_t> Services::TryGetInt(std::string_view id) const
{
    if (!settings) return std::nullopt;
    const auto value = settings->GetSetting(id);
    if (!value) return std::nullopt;
    if (const auto* i = std::get_if<int64_t>(&*value)) return *i;
    if (const auto* d = std::get_if<double>(&*value)) return static_cast<int64_t>(*d);
    return std::nullopt;
}

std::optional<double> Services::TryGetFloat(std::string_view id) const
{
    if (!settings) return std::nullopt;
    const auto value = settings->GetSetting(id);
    if (!value) return std::nullopt;
    if (const auto* d = std::get_if<double>(&*value)) return *d;
    if (const auto* i = std::get_if<int64_t>(&*value)) return static_cast<double>(*i);
    return std::nullopt;
}

ResolutionSettings ReadResolutionSettings(const Services& services)
{
    return ResolutionSettings{
        .maxBackingResolution = static_cast<uint32_t>(services.TryGetInt(CLodDirectionalVirtualShadowMaxBackingResolutionSettingName).value()),
        .maxPhysicalPages = static_cast<uint32_t>(services.TryGetInt(CLodDirectionalVirtualShadowMaxPhysicalPagesSettingName).value()),
        .lodBias = static_cast<float>(services.TryGetFloat(CLodDirectionalVirtualShadowLodBiasSettingName).value()),
        .autoLodBias = services.TryGetBool(CLodDirectionalVirtualShadowAutoLodBiasSettingName).value(),
        .autoLodBiasScale = static_cast<float>(services.TryGetFloat(CLodDirectionalVirtualShadowAutoLodBiasScaleSettingName).value()),
    };
}

} // namespace vsm
