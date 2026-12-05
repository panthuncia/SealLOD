#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <typeinfo>
#include <utility>
#include <variant>
#include <vector>

#include <BasicTelemetry/Telemetry.h>
#include <ORGModuleServices/Modules/DebugPanelService.h>
#include <ORGModuleServices/Modules/DefaultModuleHost.h>
#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/SettingsService.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>
#include <ORGModuleServices/Modules/TelemetryService.h>

#include "BasicRenderer/Modules/BrModuleHost.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodOptions.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Integrations/CLod/BrCLodFrameSource.h"
#include "Integrations/CLod/BrCLodInstanceChanges.h"
#include "Transparency/Integration/BrOitShaderInterfaces.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Pipeline/PipelineState/PSOManager.h"

namespace br::render {

	namespace {

		namespace modules = org::modules;

		// The host and the two services CLod uses, looked up once when the host is set (BrModuleHost's are fixed members).
		std::atomic<modules::IModuleHost*> g_host{ nullptr };
		std::atomic<modules::ISettingsService*> g_settings{ nullptr };
		std::atomic<modules::ITelemetryService*> g_telemetry{ nullptr };
		std::atomic<modules::IDebugPanelService*> g_panels{ nullptr };
		std::atomic<modules::IModulePipelineService*> g_pipelines{ nullptr };
		std::atomic<modules::IShaderInterfaceService*> g_shaderInterfaces{ nullptr };
		// The frame source a host set (null: BasicRenderer's own). The atomic is what readers load; the owner, under its mutex,
		// keeps it alive until it is replaced.
		std::atomic<const clod::ICLodFrameSource*> g_frameSource{ nullptr };
		std::mutex g_frameSourceMutex;
		std::shared_ptr<const clod::ICLodFrameSource> g_frameSourceOwner;

		// CLod's own panel service, for when no host is set or the host offers none. Never destroyed before exit, so a
		// registration that outlives a host still points somewhere valid.
		modules::DefaultDebugPanelService& OwnDebugPanels() {
			static modules::DefaultDebugPanelService panels;
			return panels;
		}

		// CLod's own shader interface service, with BasicRenderer's implementations of CLod's interfaces and of the transparency
		// shading interface CLod's transparent passes call, for when no host is set or the host offers none (SARP sets no host).
		// Never destroyed before exit, like the panels.
		modules::DefaultShaderInterfaceService& OwnShaderInterfaces() {
			static modules::DefaultShaderInterfaceService& service = [] () -> modules::DefaultShaderInterfaceService& {
				static modules::DefaultShaderInterfaceService own;
				RegisterBrCLodShaderInterfaces(own);
				RegisterBrOitShaderInterfaces(own);
				return own;
			}();
			return service;
		}

		modules::ISettingsService* HostSettings() { return g_settings.load(std::memory_order_acquire); }

		std::optional<bool> ToBool(const modules::SettingValue& value) {
			if (const auto* b = std::get_if<bool>(&value)) return *b;
			return std::nullopt;
		}

		std::optional<int64_t> ToInt(const modules::SettingValue& value) {
			if (const auto* i = std::get_if<int64_t>(&value)) return *i;
			return std::nullopt;
		}

		std::optional<double> ToFloat(const modules::SettingValue& value) {
			if (const auto* d = std::get_if<double>(&value)) return *d;
			return std::nullopt;
		}

		// The renderer's getter for a setting, as the SettingsManager types it, widened; empty for another type or no setting.
		std::function<bool()> RendererBoolGetter(const std::string& name) {
			auto& settings = SettingsManager::GetInstance();
			const std::type_info* type = settings.tryGetSettingType(name);
			if (!type || *type != typeid(bool)) return {};
			return settings.getSettingGetter<bool>(name);
		}

		template<class T>
		std::function<int64_t()> Widened(std::function<T()> getter) {
			return [getter = std::move(getter)]() -> int64_t { return static_cast<int64_t>(getter()); };
		}

		std::function<double()> RendererFloatGetter(const std::string& name) {
			auto& settings = SettingsManager::GetInstance();
			const std::type_info* type = settings.tryGetSettingType(name);
			if (!type || *type != typeid(float)) return {};
			return [getter = settings.getSettingGetter<float>(name)]() -> double { return static_cast<double>(getter()); };
		}

		std::function<int64_t()> RendererIntGetter(const std::string& name) {
			auto& settings = SettingsManager::GetInstance();
			const std::type_info* type = settings.tryGetSettingType(name);
			if (!type) return {};
			if (*type == typeid(uint32_t)) return Widened(settings.getSettingGetter<uint32_t>(name));
			if (*type == typeid(int32_t)) return Widened(settings.getSettingGetter<int32_t>(name));
			if (*type == typeid(uint8_t)) return Widened(settings.getSettingGetter<uint8_t>(name));
			if (*type == typeid(uint64_t)) return Widened(settings.getSettingGetter<uint64_t>(name));
			if (*type == typeid(int64_t)) return settings.getSettingGetter<int64_t>(name);
			return {};
		}

		template<class E>
		std::function<int64_t()> WidenedEnum(std::function<E()> getter) {
			return [getter = std::move(getter)]() -> int64_t { return static_cast<int64_t>(static_cast<std::underlying_type_t<E>>(getter())); };
		}

		// The CLod enum settings, as their underlying integers (what a host's GetSetting reports for them).
		std::function<int64_t()> RendererEnumGetter(const std::string& name) {
			auto& settings = SettingsManager::GetInstance();
			const std::type_info* type = settings.tryGetSettingType(name);
			if (!type) return {};
			if (*type == typeid(CLodSoftwareRasterMode)) return WidenedEnum(settings.getSettingGetter<CLodSoftwareRasterMode>(name));
			if (*type == typeid(CLodCullingBackend)) return WidenedEnum(settings.getSettingGetter<CLodCullingBackend>(name));
			if (*type == typeid(CLodVSMRasterMode)) return WidenedEnum(settings.getSettingGetter<CLodVSMRasterMode>(name));
			if (*type == typeid(CLodTransparencyMode)) return WidenedEnum(settings.getSettingGetter<CLodTransparencyMode>(name));
			return {};
		}

	} // namespace

	void SetCLodModuleHost(org::modules::IModuleHost* host) {
		g_settings.store(host ? host->GetService<modules::ISettingsService>() : nullptr, std::memory_order_release);
		g_telemetry.store(host ? host->GetService<modules::ITelemetryService>() : nullptr, std::memory_order_release);
		g_panels.store(host ? host->GetService<modules::IDebugPanelService>() : nullptr, std::memory_order_release);
		g_pipelines.store(host ? host->GetService<modules::IModulePipelineService>() : nullptr, std::memory_order_release);
		g_shaderInterfaces.store(host ? host->GetService<modules::IShaderInterfaceService>() : nullptr, std::memory_order_release);
		g_host.store(host, std::memory_order_release);
	}

	org::modules::IModuleHost* CLodModuleHost() {
		return g_host.load(std::memory_order_acquire);
	}

	org::modules::IDebugPanelService& CLodDebugPanelService() {
		if (auto* panels = g_panels.load(std::memory_order_acquire)) return *panels;
		return OwnDebugPanels();
	}

	org::modules::IModulePipelineService& CLodPipelineService() {
		if (auto* pipelines = g_pipelines.load(std::memory_order_acquire)) return *pipelines;
		return br::GetPipelineService();
	}

	org::modules::IShaderInterfaceService& CLodShaderInterfaceService() {
		if (auto* interfaces = g_shaderInterfaces.load(std::memory_order_acquire)) return *interfaces;
		return OwnShaderInterfaces();
	}

	std::shared_ptr<const clod::ICLodInstanceChanges> CLodDefaultMovedShadowCasters() {
		return std::make_shared<BrCLodInstanceChanges>(nullptr);
	}

	const clod::ICLodFrameSource& CLodFrameSource() {
		if (const auto* source = g_frameSource.load(std::memory_order_acquire)) return *source;
		return DefaultBrCLodFrameSource();
	}

	void SetCLodFrameSource(std::shared_ptr<const clod::ICLodFrameSource> source) {
		std::shared_ptr<const clod::ICLodFrameSource> previous;
		std::lock_guard lock(g_frameSourceMutex);
		g_frameSource.store(source.get(), std::memory_order_release);
		previous = std::exchange(g_frameSourceOwner, std::move(source));
	}

	namespace {
		std::mutex g_shadingDefinesMutex;
		CLodHostShadingDefinesProvider g_shadingDefines;

		// BasicRenderer's lighting defines, as its own deferred and forward pipelines take them (no material features).
		std::vector<modules::PipelineShaderDefine> BrShadingDefines(uint32_t hostPipelineFlags) {
			std::vector<modules::PipelineShaderDefine> out;
			for (const auto& define : PSOManager::GetInstance().GetShaderDefines(hostPipelineFlags, MaterialCompileNone))
				out.push_back({ define.Name ? define.Name : L"", define.Value ? define.Value : L"" });
			return out;
		}
	} // namespace

	std::vector<org::modules::PipelineShaderDefine> CLodHostShadingDefines(uint32_t hostPipelineFlags) {
		CLodHostShadingDefinesProvider provider;
		{
			std::lock_guard lock(g_shadingDefinesMutex);
			provider = g_shadingDefines;
		}
		return provider ? provider(hostPipelineFlags) : BrShadingDefines(hostPipelineFlags);
	}

	void SetCLodHostShadingDefines(CLodHostShadingDefinesProvider provider) {
		std::lock_guard lock(g_shadingDefinesMutex);
		g_shadingDefines = std::move(provider);
	}

	void CLodDrawDebugPanels(const std::function<void(const std::string& name, const std::function<void()>& draw)>& drawPanel) {
		if (!drawPanel) return;
		if (!g_panels.load(std::memory_order_acquire)) {
			OwnDebugPanels().DrawPanels(drawPanel);
			return;
		}
		// BasicRenderer's host keeps module panels for the application's menu, which is this renderer's menu.
		if (const auto* host = dynamic_cast<const br::BrModuleHost*>(CLodModuleHost())) host->DrawDebugPanels(drawPanel);
	}

	void CLodSetGauge(std::string_view name, int64_t value) {
		if (auto* telemetry = g_telemetry.load(std::memory_order_acquire)) {
			telemetry->SetGauge(name, value);
			return;
		}
		basic_telemetry::SetGauge(name, value);
	}

	void CLodAddCounter(std::string_view name, int64_t delta) {
		if (auto* telemetry = g_telemetry.load(std::memory_order_acquire)) {
			telemetry->AddCounter(name, delta);
			return;
		}
		basic_telemetry::AddCounter(name, delta);
	}

	void CLodMaxGauge(std::string_view name, int64_t value) {
		if (auto* telemetry = g_telemetry.load(std::memory_order_acquire)) {
			telemetry->MaxGauge(name, value);
			return;
		}
		basic_telemetry::MaxGauge(name, value);
	}

	void CLodRecord(std::string_view name, uint64_t value) {
		if (auto* telemetry = g_telemetry.load(std::memory_order_acquire)) {
			telemetry->Record(name, value);
			return;
		}
		basic_telemetry::Record(name, value);
	}

	bool CLodTelemetryEnabled() {
		if (auto* telemetry = g_telemetry.load(std::memory_order_acquire)) return telemetry->Enabled();
		return basic_telemetry::Enabled();
	}

	std::optional<bool> CLodTryGetBoolSetting(std::string_view name) {
		if (auto* settings = HostSettings()) {
			const auto value = settings->GetSetting(name);
			return value ? ToBool(*value) : std::nullopt;
		}
		const auto getter = RendererBoolGetter(std::string(name));
		if (!getter) return std::nullopt;
		return getter();
	}

	std::optional<int64_t> CLodTryGetIntSetting(std::string_view name) {
		if (auto* settings = HostSettings()) {
			const auto value = settings->GetSetting(name);
			return value ? ToInt(*value) : std::nullopt;
		}
		const auto getter = RendererIntGetter(std::string(name));
		if (!getter) return std::nullopt;
		return getter();
	}

	std::optional<double> CLodTryGetFloatSetting(std::string_view name) {
		if (auto* settings = HostSettings()) {
			const auto value = settings->GetSetting(name);
			return value ? ToFloat(*value) : std::nullopt;
		}
		const auto getter = RendererFloatGetter(std::string(name));
		if (!getter) return std::nullopt;
		return getter();
	}

	// With a host, the host's reader for the setting, made once (no lookup by name per read); without one, the renderer's
	// getter. Which one is fixed when the getter is made.
	std::function<bool()> CLodBoolSettingGetter(std::string_view name) {
		if (auto* settings = HostSettings()) {
			auto reader = settings->MakeSettingReader(name);
			if (!reader) return {};
			return [reader = std::move(reader)]() -> bool {
				const auto value = reader();
				const auto b = value ? ToBool(*value) : std::nullopt;
				return b.value_or(false);
			};
		}
		return RendererBoolGetter(std::string(name));
	}

	std::function<int64_t()> CLodIntSettingGetter(std::string_view name) {
		if (auto* settings = HostSettings()) {
			auto reader = settings->MakeSettingReader(name);
			if (!reader) return {};
			return [reader = std::move(reader)]() -> int64_t {
				const auto value = reader();
				const auto i = value ? ToInt(*value) : std::nullopt;
				return i.value_or(0);
			};
		}
		return RendererIntGetter(std::string(name));
	}

	std::function<double()> CLodFloatSettingGetter(std::string_view name) {
		if (auto* settings = HostSettings()) {
			auto reader = settings->MakeSettingReader(name);
			if (!reader) return {};
			return [reader = std::move(reader)]() -> double {
				const auto value = reader();
				const auto d = value ? ToFloat(*value) : std::nullopt;
				return d.value_or(0.0);
			};
		}
		return RendererFloatGetter(std::string(name));
	}

	std::optional<int64_t> CLodTryGetEnumSettingValue(std::string_view name) {
		if (auto* settings = HostSettings()) {
			const auto value = settings->GetSetting(name);
			return value ? ToInt(*value) : std::nullopt;
		}
		const auto getter = RendererEnumGetter(std::string(name));
		if (!getter) return std::nullopt;
		return getter();
	}

	std::function<int64_t()> CLodEnumSettingValueGetter(std::string_view name) {
		if (auto* settings = HostSettings()) {
			auto reader = settings->MakeSettingReader(name);
			if (!reader) return {};
			return [reader = std::move(reader)]() -> int64_t {
				const auto value = reader();
				const auto i = value ? ToInt(*value) : std::nullopt;
				return i.value_or(0);
			};
		}
		return RendererEnumGetter(std::string(name));
	}

} // namespace br::render
