#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <ORGModuleServices/Modules/SettingsService.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodOptions.h"

// CLod's settings, declared by CLod: name, the type the renderer stores it as, default, range, category and the names of an
// enum's values. Two ways in:
// - BasicRenderer registers the table with its SettingsManager when it registers its own settings (Renderer::SetSettings),
//   with or without a module host, so its code, the settings snapshot, control commands and C# scenarios see every CLod
//   setting under the same name, type and default as before;
// - CLodExtension registers it through the module host's ISettingsService (RegisterCLodSettingsWithModuleHost). BasicRenderer's
//   host accepts a setting it already holds when the kinds agree and keeps its value; another host keeps them itself.
namespace br::render {

	// A CLod setting's default, as the type the renderer stores it as.
	using CLodSettingDefault = std::variant<bool, int32_t, uint32_t, float, CLodCullingBackend, CLodSoftwareRasterMode, CLodVSMRasterMode,
		CLodTransparencyMode, CLodLodHeightMode, std::vector<uint32_t>, std::vector<std::string>>;

	struct CLodSettingDecl {
		std::string name;
		CLodSettingDefault defaultValue;
		// Int and Float: the inclusive range a host may enforce; none is unbounded. Enum: its range is enumNames.
		std::optional<double> minimum;
		std::optional<double> maximum;
		std::vector<std::string> enumNames;
		std::string category;
		std::string description;
	};

	// Defaults that come from the host's configuration rather than from CLod.
	struct CLodSettingHostDefaults {
		bool reyesRasterizationDisabled = false;  // clodDisableReyesRasterization: the pipeline recipe's Reyes mode is Disabled
	};

	// Every CLod setting, in the order the renderer registered them. Defaults taken from the environment (SARP_CLOD_*) are read
	// when this is called.
	std::vector<CLodSettingDecl> MakeCLodSettingDeclarations(const CLodSettingHostDefaults& hostDefaults = {});

	// The declaration as a module setting. None for a list setting, which module settings have no type for.
	std::optional<org::modules::SettingDesc> ToModuleSettingDesc(const CLodSettingDecl& decl);

	// Registers every declaration a module setting can describe. Returns how many the service refused.
	size_t RegisterCLodSettings(org::modules::ISettingsService& settings, const CLodSettingHostDefaults& hostDefaults = {});

	// CLod's module-init registrations with the host CLod uses (CLodModuleHost): its settings, once per host, through the host's
	// ISettingsService, and its debug panels (clod::EnsureCLodDebugPanelsRegistered). Without a host only the panels are
	// registered, with CLod's own panel service. Any thread.
	void RegisterCLodWithModuleHost();

	// Hands each declaration's name and default, typed as the renderer stores it, to registerTyped(const std::string& name,
	// const T& value): SettingsManager::registerSetting<T> takes the pair as it is.
	template<class F>
	void ForEachCLodSettingDefault(const std::vector<CLodSettingDecl>& declarations, F&& registerTyped) {
		for (const auto& decl : declarations) {
			std::visit([&](const auto& value) { registerTyped(decl.name, value); }, decl.defaultValue);
		}
	}

} // namespace br::render
