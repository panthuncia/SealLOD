#include "Render/ShaderAPI.h"
#include <BasicRenderer/Modules/BrModuleHost.h>
#include "Runtime/Publication/BrModulePublicationService.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <variant>
#include <vector>

#include <BasicTelemetry/Telemetry.h>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <ORGModuleServices/PathText.h>
#include <ORGModuleServices/Modules/CommandService.h>
#include <ORGModuleServices/Modules/DebugPanelService.h>
#include <ORGModuleServices/Modules/DefaultModuleHost.h>
#include <ORGModuleServices/Modules/DeviceInfoService.h>
#include <ORGModuleServices/Modules/FileReadService.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/PublicationService.h>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>
#include <ORGModuleServices/Modules/ReadbackService.h>
#include <ORGModuleServices/Modules/SettingsService.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>
#include <ORGMaterials/SurfaceContract.h>
#include <ORGModuleServices/Modules/TelemetryService.h>
#include <ORGModuleServices/Modules/TextureService.h>
#include <ORGModuleServices/Modules/UpscalerHintsService.h>
#include <ORGModuleServices/Programs/ShaderIncludePrefixes.h>

#include <BasicRenderer/Diagnostics/ControlCommandRegistry.h>
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include "Integrations/Materials/BrSurfaceNames.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include "Pipeline/PipelineState/PipelineLibrary.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "Runtime/Device/RenderDeviceAccess.h"
#include <BasicRenderer/Extensions/SettingAccess.h>
#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <BasicRenderer/Extensions/ShaderCompilationTypes.h>
#include "PostProcessing/Upscaling/UpscalerReactiveMask.h"
#include <BasicRenderer/Pipeline/CLodOptions.h>
#include <BasicRenderer/Pipeline/PipelineDesc.h>

#include "Resources/Resource.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/IO/DirectStorageManager.h"
#include "Runtime/Settings/SettingsManager.h"

// The module shader ABI v1 is BasicRenderer's standard layout: module pipelines are built on the standard layouts as they are.
static_assert(org::modules::abi::MiscUintRootParameterIndex == static_cast<uint32_t>(::MiscUintRootParameterIndex));
static_assert(org::modules::abi::ResourceDescriptorIndicesRootParameterIndex == static_cast<uint32_t>(::ResourceDescriptorIndicesRootParameterIndex));
static_assert(org::modules::abi::IndirectCommandSignatureRootSignatureIndex == static_cast<uint32_t>(::IndirectCommandSignatureRootSignatureIndex));
static_assert(org::modules::abi::NumRootSignatureParameters == static_cast<uint32_t>(::NumRootSignatureParameters));
static_assert(org::modules::abi::MiscUintRootSignatureIndex == ::MiscUintRootSignatureIndex);
static_assert(org::modules::abi::ResourceDescriptorIndicesRootSignatureIndex == ::ResourceDescriptorIndicesRootSignatureIndex);
static_assert(org::modules::abi::NumMiscUintRootConstants == ::NumMiscUintRootConstants);
// The root signature takes its slot count from ORG (PSOManager); ShaderBuffers.h's ResourceDescriptorIndex enum stops at 30 and
// is not the layout.
static_assert(org::modules::abi::NumResourceDescriptorIndicesRootConstants == org::shaderapi::kNumResourceDescriptorIndicesRootConstants);
static_assert(org::modules::abi::NumIndirectCommandSignatureRootConstants == static_cast<uint32_t>(::NumIndirectCommandSignatureRootConstants));

namespace br {

namespace {

namespace modules = org::modules;

// Settings: a module's own settings live in memory (they have ranges and categories, which the renderer's settings lack);
// every other id reaches the renderer's settings by name.
class BrSettingsService final : public modules::ISettingsService {
public:
	bool RegisterSetting(const modules::SettingDesc& desc) override {
		// A module may declare a setting the renderer already holds: CLod's table, which the renderer registers itself when it
		// registers its own settings, so its code, the snapshot and by-name access see it from the start. That is accepted when
		// the kinds agree, and the renderer's setting, value and observers stay as they are. Of another kind it is refused: a
		// module setting may not shadow one of the renderer's.
		if (const std::type_info* type = SettingsManager::GetInstance().tryGetSettingType(desc.id)) {
			if (RendererTypeMatches(*type, desc.type)) return true;
			spdlog::warn("Module setting '{}' refused: the renderer has a setting of that name of another type", desc.id);
			return false;
		}
		return m_module.RegisterSetting(desc);
	}

	std::optional<modules::SettingValue> GetSetting(std::string_view id) const override {
		if (auto value = m_module.GetSetting(id)) return value;
		return ReadRendererSetting(std::string(id));
	}

	// Renderer settings of the typed-getter kinds read through that getter, made once, as ReadRendererSetting reads them.
	SettingReader MakeSettingReader(std::string_view id) const override {
		if (m_module.GetSetting(id)) return modules::ISettingsService::MakeSettingReader(id);
		const std::string name(id);
		auto& settings = SettingsManager::GetInstance();
		const std::type_info* type = settings.tryGetSettingType(name);
		if (!type) return {};
		if (*type == typeid(bool)) return [g = settings.getSettingGetter<bool>(name)]() -> std::optional<modules::SettingValue> { return modules::SettingValue{ g() }; };
		if (*type == typeid(float)) return [g = settings.getSettingGetter<float>(name)]() -> std::optional<modules::SettingValue> { return modules::SettingValue{ static_cast<double>(g()) }; };
		if (*type == typeid(uint32_t)) return [g = settings.getSettingGetter<uint32_t>(name)]() -> std::optional<modules::SettingValue> { return modules::SettingValue{ static_cast<int64_t>(g()) }; };
		if (*type == typeid(int32_t)) return [g = settings.getSettingGetter<int32_t>(name)]() -> std::optional<modules::SettingValue> { return modules::SettingValue{ static_cast<int64_t>(g()) }; };
		if (*type == typeid(uint8_t)) return [g = settings.getSettingGetter<uint8_t>(name)]() -> std::optional<modules::SettingValue> { return modules::SettingValue{ static_cast<int64_t>(g()) }; };
		if (*type == typeid(uint64_t)) return [g = settings.getSettingGetter<uint64_t>(name)]() -> std::optional<modules::SettingValue> { return modules::SettingValue{ static_cast<int64_t>(g()) }; };
		if (*type == typeid(int64_t)) return [g = settings.getSettingGetter<int64_t>(name)]() -> std::optional<modules::SettingValue> { return modules::SettingValue{ g() }; };
		if (*type == typeid(org::clod::CLodSoftwareRasterMode)) return EnumReader<org::clod::CLodSoftwareRasterMode>(name);
		if (*type == typeid(org::clod::CLodCullingBackend)) return EnumReader<org::clod::CLodCullingBackend>(name);
		if (*type == typeid(org::clod::CLodVSMRasterMode)) return EnumReader<org::clod::CLodVSMRasterMode>(name);
		if (*type == typeid(org::clod::CLodTransparencyMode)) return EnumReader<org::clod::CLodTransparencyMode>(name);
		return [name] { return ReadRendererSetting(name); };
	}

	bool SetSetting(std::string_view id, const modules::SettingValue& value) override {
		if (m_module.GetSetting(id)) return m_module.SetSetting(id, value);
		const std::string name(id);
		if (!SettingsManager::GetInstance().tryGetSetting(name)) return false;
		try {
			// False there means it already held the value: accepted, and nothing runs.
			br::extensions::WriteSettingValue(name, std::visit([](const auto& v) -> br::extensions::SettingValue { return v; }, value));
			return true;
		} catch (const std::exception&) {
			return false;
		}
	}

	modules::Registration SubscribeSetting(std::string_view id, std::function<void(const modules::SettingValue&)> onChange) override {
		if (!onChange) return {};
		if (m_module.GetSetting(id)) return m_module.SubscribeSetting(id, std::move(onChange));
		return SubscribeRendererSetting(std::string(id), std::move(onChange));
	}

private:
	static bool IsRendererInteger(const std::type_info& type) {
		return type == typeid(uint32_t) || type == typeid(int32_t) || type == typeid(uint8_t) || type == typeid(uint16_t) ||
			type == typeid(uint64_t) || type == typeid(int64_t);
	}

	// Whether a renderer setting of that C++ type can be the module setting kind (enums: the CLod enums, or an integer).
	static bool RendererTypeMatches(const std::type_info& type, modules::SettingType kind) {
		switch (kind) {
		case modules::SettingType::Bool: return type == typeid(bool);
		case modules::SettingType::Float: return type == typeid(float) || type == typeid(double);
		case modules::SettingType::Int: return IsRendererInteger(type);
		case modules::SettingType::Enum:
			return IsRendererInteger(type) || type == typeid(org::clod::CLodSoftwareRasterMode) || type == typeid(org::clod::CLodCullingBackend) ||
				type == typeid(org::clod::CLodVSMRasterMode) || type == typeid(org::clod::CLodTransparencyMode) || type == typeid(org::clod::CLodLodHeightMode);
		case modules::SettingType::String: return type == typeid(std::string);
		}
		return false;
	}

	// An enum setting as its underlying integer, through the typed getter (snapshot-aware), as ReadSettingValue reports enums.
	template<class E>
	static modules::SettingValue EnumValue(E value) {
		return modules::SettingValue{ static_cast<int64_t>(static_cast<std::underlying_type_t<E>>(value)) };
	}

	template<class E>
	static SettingReader EnumReader(const std::string& name) {
		return [g = SettingsManager::GetInstance().getSettingGetter<E>(name)]() -> std::optional<modules::SettingValue> { return EnumValue(g()); };
	}

	// The setting as its getters read it: inside a settings snapshot scope (a graph build), the snapshot's copy, as
	// br::extensions::ReadBoolSetting reads it. Types without a typed getter here go through the by-name value, which is live.
	static std::optional<modules::SettingValue> ReadRendererSetting(const std::string& name) {
		auto& settings = SettingsManager::GetInstance();
		const std::type_info* type = settings.tryGetSettingType(name);
		if (!type) return std::nullopt;
		if (*type == typeid(bool)) return modules::SettingValue{ settings.getSettingGetter<bool>(name)() };
		if (*type == typeid(float)) return modules::SettingValue{ static_cast<double>(settings.getSettingGetter<float>(name)()) };
		if (*type == typeid(uint32_t)) return modules::SettingValue{ static_cast<int64_t>(settings.getSettingGetter<uint32_t>(name)()) };
		if (*type == typeid(int32_t)) return modules::SettingValue{ static_cast<int64_t>(settings.getSettingGetter<int32_t>(name)()) };
		if (*type == typeid(uint8_t)) return modules::SettingValue{ static_cast<int64_t>(settings.getSettingGetter<uint8_t>(name)()) };
		if (*type == typeid(uint64_t)) return modules::SettingValue{ static_cast<int64_t>(settings.getSettingGetter<uint64_t>(name)()) };
		if (*type == typeid(int64_t)) return modules::SettingValue{ settings.getSettingGetter<int64_t>(name)() };
		// The CLod enums CLod reads during graph builds: through the typed getter too, so a snapshot scope is honoured.
		if (*type == typeid(org::clod::CLodSoftwareRasterMode)) return EnumValue(settings.getSettingGetter<org::clod::CLodSoftwareRasterMode>(name)());
		if (*type == typeid(org::clod::CLodCullingBackend)) return EnumValue(settings.getSettingGetter<org::clod::CLodCullingBackend>(name)());
		if (*type == typeid(org::clod::CLodVSMRasterMode)) return EnumValue(settings.getSettingGetter<org::clod::CLodVSMRasterMode>(name)());
		if (*type == typeid(org::clod::CLodTransparencyMode)) return EnumValue(settings.getSettingGetter<org::clod::CLodTransparencyMode>(name)());
		br::extensions::SettingValue value;
		try {
			value = br::extensions::ReadSettingValue(name);
		} catch (const std::exception&) {
			return std::nullopt;
		}
		if (const auto* b = std::get_if<bool>(&value)) return modules::SettingValue{ *b };
		if (const auto* i = std::get_if<int64_t>(&value)) return modules::SettingValue{ *i };
		if (const auto* u = std::get_if<uint64_t>(&value)) return modules::SettingValue{ static_cast<int64_t>(*u) };
		if (const auto* d = std::get_if<double>(&value)) return modules::SettingValue{ *d };
		if (const auto* s = std::get_if<std::string>(&value)) return modules::SettingValue{ *s };
		return std::nullopt;  // lists, callbacks: no plain value
	}

	template<class T>
	static modules::Registration Observe(const std::string& name, std::function<void(const modules::SettingValue&)> onChange,
		modules::SettingValue (*convert)(const T&)) {
		auto subscription = std::make_shared<br::extensions::SettingSubscription>(SettingsManager::GetInstance().addObserver<T>(name,
			std::function<void(const T&)>([onChange = std::move(onChange), convert](const T& value) { onChange(convert(value)); })));
		// The settings manager is process-wide, so cancelling after this service went is safe.
		return modules::Registration([subscription] { subscription->cancel(); });
	}

	// Renderer settings of the types modules read (bool, float and the integers). Another type gets no subscription.
	static modules::Registration SubscribeRendererSetting(const std::string& name, std::function<void(const modules::SettingValue&)> onChange) {
		const std::type_info* type = SettingsManager::GetInstance().tryGetSettingType(name);
		if (!type) return {};
		if (*type == typeid(bool))
			return Observe<bool>(name, std::move(onChange), [](const bool& v) { return modules::SettingValue{ v }; });
		if (*type == typeid(float))
			return Observe<float>(name, std::move(onChange), [](const float& v) { return modules::SettingValue{ static_cast<double>(v) }; });
		if (*type == typeid(uint32_t))
			return Observe<uint32_t>(name, std::move(onChange), [](const uint32_t& v) { return modules::SettingValue{ static_cast<int64_t>(v) }; });
		if (*type == typeid(int32_t))
			return Observe<int32_t>(name, std::move(onChange), [](const int32_t& v) { return modules::SettingValue{ static_cast<int64_t>(v) }; });
		if (*type == typeid(uint8_t))
			return Observe<uint8_t>(name, std::move(onChange), [](const uint8_t& v) { return modules::SettingValue{ static_cast<int64_t>(v) }; });
		return {};
	}

	modules::DefaultSettingsService m_module;
};

// Commands go into the application's ControlCommandRegistry, which builds the replies (fields, "ok", "request_id").
class BrCommandService final : public modules::ICommandService {
public:
	explicit BrCommandService(br::diagnostics::ControlCommandRegistry& registry) : m_state(std::make_shared<State>()) {
		m_state->registry = &registry;
	}

	modules::Registration RegisterCommand(modules::CommandDesc desc, modules::CommandHandler handler) override {
		if (desc.name.empty() || !handler) return {};
		auto shared = std::make_shared<const modules::CommandHandler>(std::move(handler));
		uint64_t token = 0;
		{
			std::scoped_lock lock(m_state->mutex);
			token = m_state->nextToken++;
			m_state->owners[desc.name] = token;
		}
		m_state->registry->Register(desc.name, [shared](const br::diagnostics::ControlRequest& request) -> nlohmann::json {
			const std::string args = request.args.dump();
			modules::CommandReply reply = (*shared)(modules::CommandRequest{ request.command, args });
			if (!reply.ok) throw std::runtime_error(reply.text);
			if (reply.text.empty()) return nlohmann::json();
			return nlohmann::json::parse(reply.text);
		});
		return modules::Registration([weak = std::weak_ptr<State>(m_state), name = desc.name, token] {
			const auto state = weak.lock();
			if (!state) return;
			{
				std::scoped_lock lock(state->mutex);
				// Only the command this registration made: a later registration of the name replaced it and owns it now.
				const auto found = state->owners.find(name);
				if (found == state->owners.end() || found->second != token) return;
				state->owners.erase(found);
			}
			state->registry->Unregister(name);
		});
	}

private:
	struct State {
		br::diagnostics::ControlCommandRegistry* registry = nullptr;
		std::mutex mutex;
		std::map<std::string, uint64_t, std::less<>> owners;
		uint64_t nextToken = 1;
	};
	std::shared_ptr<State> m_state;
};

modules::ReadbackResult ToModuleResult(br::ReadbackCaptureResult&& result) {
	modules::ReadbackResult out;
	out.data = std::move(result.data);
	out.layouts = std::move(result.layouts);
	out.format = result.format;
	out.width = result.width;
	out.height = result.height;
	out.depth = result.depth;
	return out;
}

class BrReadbackService final : public modules::IReadbackService {
public:
	explicit BrReadbackService(std::function<std::shared_ptr<org::Resource>(std::string_view)> resolve) : m_resolve(std::move(resolve)) {}

	bool RequestAfterGraph(org::Resource* resource, const org::RangeSpec& range, modules::ReadbackCallback callback) override {
		if (!resource || !callback) return false;
		auto* readbacks = br::GetReadbackCaptureService();
		if (!readbacks) return false;
		readbacks->RequestReadbackCaptureAfterGraph(resource, range, [callback = std::move(callback)](br::ReadbackCaptureResult&& result) {
			callback(ToModuleResult(std::move(result)));
		});
		return true;
	}

	// The renderer's after-graph captures take a resource, so the name is resolved now, through the application's resolver.
	bool RequestAfterGraph(std::string_view resourceName, const org::RangeSpec& range, modules::ReadbackCallback callback) override {
		if (!m_resolve || resourceName.empty() || !callback) return false;
		const std::shared_ptr<org::Resource> resource = m_resolve(resourceName);
		if (!resource) return false;
		return RequestAfterGraph(resource.get(), range, std::move(callback));
	}

private:
	std::function<std::shared_ptr<org::Resource>(std::string_view)> m_resolve;
};

class BrUpscalerHintsService final : public modules::IUpscalerHintsService {
public:
	void SetReactiveMask(std::shared_ptr<org::PixelBuffer> mask) override { br::render::SetUpscalerReactiveMask(std::move(mask)); }
};

// Pipelines. A module handle wraps the library's handle; the same library pipeline gets the same module handle while one lives.
// A requested pipeline (RequestPipeline) keeps its library entry, to answer Ready from the primary device's build.
class BrPipelineSource final : public modules::IPipelineSource {
public:
	explicit BrPipelineSource(br::PipelineState state, br::PipelineLibraryEntryPtr entry = {})
		: m_state(std::move(state)), m_entry(std::move(entry)) {}
	std::shared_ptr<const org::PipelineStatePayload> Bound() const override { return m_state.Bound(); }
	const org::PipelineStatePayload* Peek() const noexcept override { return m_state.PeekPayload(); }
	std::shared_ptr<const org::PipelineStatePayload> PayloadFor(org::BackendInstanceId device) const override { return m_state.GetPayload(device); }
	bool Ready() const noexcept override {
		return !m_entry || m_entry->Status(org::DeviceInstanceId::Primary) == br::PipelineBuildStatus::Ready;
	}
	bool Failed() const noexcept override {
		return m_entry && m_entry->Status(org::DeviceInstanceId::Primary) == br::PipelineBuildStatus::Failed;
	}

private:
	br::PipelineState m_state;
	br::PipelineLibraryEntryPtr m_entry;
};

class BrCommandSignatureSource final : public modules::ICommandSignatureSource {
public:
	explicit BrCommandSignatureSource(br::CommandSignatureState state) : m_state(std::move(state)) {}
	std::shared_ptr<const rhi::CommandSignaturePtr> Primary() const override { return m_state.Primary(); }

private:
	br::CommandSignatureState m_state;
};

br::PipelineShaderSource ToBr(const modules::PipelineShaderSource& source) {
	return br::PipelineShaderSource{ source.path, source.entry, source.target };
}
std::optional<br::PipelineShaderSource> ToBr(const std::optional<modules::PipelineShaderSource>& source) {
	if (!source) return std::nullopt;
	return ToBr(*source);
}
std::vector<br::PipelineShaderDefine> ToBr(const std::vector<modules::PipelineShaderDefine>& defines) {
	std::vector<br::PipelineShaderDefine> out;
	out.reserve(defines.size());
	for (const auto& define : defines) out.push_back(br::PipelineShaderDefine{ define.name, define.value });
	return out;
}

std::string NormalizedPrefix(std::string prefix) {
	std::replace(prefix.begin(), prefix.end(), '\\', '/');
	if (!prefix.empty() && prefix.back() != '/') prefix.push_back('/');
	return prefix;
}

bool SameDirectory(const std::filesystem::path& a, const std::filesystem::path& b) {
	std::error_code error;
	if (std::filesystem::equivalent(a, b, error)) return true;
	return a.lexically_normal() == b.lexically_normal();
}

class BrPipelineService final : public modules::IModulePipelineService {
public:
	// Module shader roots become virtual include prefixes, shared by the renderer's compiler and OMS programs. The renderer's
	// named-slot scan accepts any name outside its own Builtin:: check, so the root's slot prefixes need no registration.
	bool RegisterShaderRoot(const modules::ShaderRootDesc& root) override {
		const std::string prefix = NormalizedPrefix(root.virtualPrefix);
		if (prefix.empty() || prefix == "/" || root.directory.empty()) return false;
		std::scoped_lock lock(m_mutex);
		for (const auto& existing : org::services::ShaderIncludePrefixes()) {
			if (existing.prefix != prefix) continue;
			if (SameDirectory(existing.directory, root.directory)) return true;
			spdlog::error("Module shader root '{}' refused: it is registered for {}, not {}", prefix, org::PathText(existing.directory),
				org::PathText(root.directory));
			return false;
		}
		br::RegisterShaderIncludePrefix(prefix, root.directory);
		return true;
	}

	modules::ModulePipeline DeclarePipeline(const modules::ComputePipelineDesc& desc) override {
		return Declare(ToBrDesc(desc), desc.name);
	}

	modules::ModulePipeline DeclarePipeline(const modules::GraphicsPipelineDesc& desc) override {
		return Declare(ToBrDesc(desc), desc.name);
	}

	modules::ModulePipeline RequestPipeline(const modules::ComputePipelineDesc& desc) override {
		return Request(ToBrDesc(desc), desc.name);
	}

	modules::ModulePipeline RequestPipeline(const modules::GraphicsPipelineDesc& desc) override {
		return Request(ToBrDesc(desc), desc.name);
	}

	static br::PipelineDesc ToBrDesc(const modules::ComputePipelineDesc& desc) {
		br::ComputePipelineDesc out;
		out.shader = ToBr(desc.shader);
		out.name = desc.name;
		out.defines = ToBr(desc.defines);
		out.layout = br::PipelineLayoutRef::StandardCompute();
		return br::PipelineDesc{ std::move(out) };
	}

	static br::PipelineDesc ToBrDesc(const modules::GraphicsPipelineDesc& desc) {
		br::GraphicsPipelineDesc out;
		out.vertex = ToBr(desc.vertex);
		out.amplification = ToBr(desc.amplification);
		out.mesh = ToBr(desc.mesh);
		out.pixel = ToBr(desc.pixel);
		out.name = desc.name;
		out.defines = ToBr(desc.defines);
		out.layout = br::PipelineLayoutRef::StandardGraphics();
		out.raster = desc.raster;
		out.blend = desc.blend;
		out.depth = desc.depth;
		out.renderTargets = desc.renderTargets;
		out.depthFormat = desc.depthFormat;
		out.sample = desc.sample;
		out.topology = desc.topology;
		return br::PipelineDesc{ std::move(out) };
	}

	// The library through the renderer's compiler (recorded in the compile manifest like any library), the program on the
	// standard compute layout, built on the primary device.
	modules::ModuleWorkGraph BuildWorkGraph(const modules::WorkGraphPipelineDesc& desc) override {
		try {
			std::vector<DxcDefine> defines;
			defines.reserve(desc.defines.size());
			for (const auto& define : desc.defines) defines.push_back({ define.name.c_str(), define.value.c_str() });
			auto& manager = PSOManager::GetInstance();
			const ShaderLibraryInfo libraryInfo(desc.library.path, desc.library.target.empty() ? std::wstring(L"lib_6_8") : desc.library.target);
			auto compiled = manager.CompileShaderLibrary(libraryInfo, defines);

			std::vector<rhi::ShaderExportDesc> exports;
			exports.reserve(desc.exports.size());
			for (const auto& name : desc.exports) exports.push_back({ name.c_str(), nullptr });
			std::vector<rhi::NodeIDDesc> entryPoints;
			entryPoints.reserve(desc.entryPoints.size());
			for (const auto& entry : desc.entryPoints) entryPoints.push_back({ entry.node.c_str(), entry.arrayIndex });
			rhi::ShaderLibraryDesc library{};
			library.dxil = rhi::ShaderBinary{ compiled.libraryBlob->GetBufferPointer(), static_cast<uint32_t>(compiled.libraryBlob->GetBufferSize()) };
			library.exports = rhi::Span<rhi::ShaderExportDesc>(exports.data(), static_cast<uint32_t>(exports.size()));

			const auto layout = manager.GetComputeRootSignature().GetHandle();
			rhi::WorkGraphDesc graphDesc{};
			graphDesc.programName = desc.programName.c_str();
			graphDesc.flags = desc.flags;
			graphDesc.globalRootSignature = layout;
			graphDesc.libraries = rhi::Span<rhi::ShaderLibraryDesc>(&library, 1);
			graphDesc.entrypoints = rhi::Span<rhi::NodeIDDesc>(entryPoints.data(), static_cast<uint32_t>(entryPoints.size()));
			graphDesc.allowStateObjectAdditions = false;
			graphDesc.debugName = desc.name.empty() ? nullptr : desc.name.c_str();

			modules::ModuleWorkGraph result;
			result.graph = std::make_shared<rhi::WorkGraphPtr>();
			DeviceManager::GetInstance().GetDevice().CreateWorkGraph(graphDesc, *result.graph);
			if (!*result.graph) throw std::runtime_error("the device made no work graph");
			auto slots = std::make_shared<org::PipelineStatePayload>(rhi::PipelinePtr{}, compiled.resourceIDsHash,
				std::move(compiled.resourceDescriptorSlots), 1u, 0u, 0u, desc.programName + " work graph");
			slots->layout = layout;
			slots->layoutOwner = manager.CaptureLayoutOwner(layout);
			result.slots = std::move(slots);
			return result;
		} catch (const std::exception& error) {
			spdlog::error("Module work graph '{}' could not be built: {}", desc.name, error.what());
			return {};
		}
	}

	// BuildWorkGraph on a thread of its own: the compile (a store hit when warm) and the state object's creation stay off the frame.
	// A work graph is rebuilt rarely (a host displacement variant, a shader reload), so a thread per build is enough.
	modules::ModuleWorkGraphRequest RequestWorkGraph(const modules::WorkGraphPipelineDesc& desc) override {
		return modules::ModuleWorkGraphRequest(std::async(std::launch::async, [this, desc] { return BuildWorkGraph(desc); }).share());
	}

	modules::ModuleCommandSignature DeclareCommandSignature(const modules::CommandSignatureDesc& desc) override {
		br::CommandSignatureDesc out;
		out.args = desc.args;
		out.byteStride = desc.byteStride;
		out.layout = desc.layout == modules::abi::ModuleLayoutKind::Graphics ? br::PipelineLayoutRef::StandardGraphics()
		                                                            : br::PipelineLayoutRef::StandardCompute();
		out.unorderedSequences = desc.unorderedSequences;
		out.explicitPreprocess = desc.explicitPreprocess;
		out.name = desc.name;
		try {
			return modules::ModuleCommandSignature(std::make_shared<const BrCommandSignatureSource>(br::render::DeclareCommandSignature(std::move(out))));
		} catch (const std::exception& error) {
			spdlog::error("Module command signature '{}' could not be declared: {}", desc.name, error.what());
			return {};
		}
	}

private:
	modules::ModulePipeline Declare(br::PipelineDesc desc, const std::string& name) {
		br::PipelineState state;
		try {
			state = br::render::DeclarePipeline(std::move(desc));
		} catch (const std::exception& error) {
			spdlog::error("Module pipeline '{}' could not be declared: {}", name, error.what());
			return {};
		}
		return Wrap(std::move(state), {});
	}

	// The library's Declare without noting the entry for the graph build's wait: Acquire, then request the primary build.
	modules::ModulePipeline Request(br::PipelineDesc desc, const std::string& name) {
		auto* library = PSOManager::GetInstance().GetPipelineLibrary();
		if (!library) return {};
		br::PipelineLibraryEntryPtr entry;
		try {
			entry = library->Acquire(std::move(desc));
			library->Request(entry, org::DeviceInstanceId::Primary);
		} catch (const std::exception& error) {
			spdlog::error("Module pipeline '{}' could not be requested: {}", name, error.what());
			return {};
		}
		return Wrap(entry->State(), entry);
	}

	// One module handle per library pipeline while one lives. A handle made by Declare answers Ready true (the graph waited
	// for it); the first handle made decides, which only matters for a description both declared and requested.
	modules::ModulePipeline Wrap(br::PipelineState state, br::PipelineLibraryEntryPtr entry) {
		const auto slot = state.GetSlot();
		std::scoped_lock lock(m_mutex);
		auto& cached = m_sources[slot.get()];
		if (auto source = cached.lock()) return modules::ModulePipeline(std::move(source));
		auto source = std::make_shared<const BrPipelineSource>(std::move(state), std::move(entry));
		cached = source;
		std::erase_if(m_sources, [](const auto& item) { return item.second.expired(); });
		return modules::ModulePipeline(std::move(source));
	}

	std::mutex m_mutex;
	std::map<const void*, std::weak_ptr<const BrPipelineSource>> m_sources;
};

// Telemetry is the renderer's BasicTelemetry session, under the names the module gives.
// The default service, noting a contributor that will store multi-closure records: the material system cannot know their size.
class BrShaderInterfaceService final : public modules::IShaderInterfaceService {
public:
	const modules::ShaderInterface* FindInterface(std::string_view id) const override {
		if (id == ::org::materials::surface::kRecordWriteInterface) br::render::NoteBrSurfaceRecordContributor();
		return m_interfaces.FindInterface(id);
	}
	void RegisterInterface(modules::ShaderInterface shaderInterface) override { m_interfaces.RegisterInterface(std::move(shaderInterface)); }

private:
	modules::DefaultShaderInterfaceService m_interfaces;
};

class BrTelemetryService final : public modules::ITelemetryService {
public:
	void SetGauge(std::string_view name, int64_t value) override { basic_telemetry::SetGauge(name, value); }
	void AddCounter(std::string_view name, int64_t delta) override { basic_telemetry::AddCounter(name, delta); }
	void MaxGauge(std::string_view name, int64_t value) override { basic_telemetry::MaxGauge(name, value); }
	void Record(std::string_view name, uint64_t value) override { basic_telemetry::Record(name, value); }
	bool Enabled() const override { return basic_telemetry::Enabled(); }
};

// File reads go to the DirectStorageManager, request for request: GPU reads to its GPU queue (the batch, its order and its fence
// points are the caller's; tickets hold the manager's request handle), memory reads to its system-memory queue, one blocking
// read per region.
class BrFileReadService final : public modules::IFileReadService {
public:
	bool CanReadToGpu() const override { return DirectStorageManager::GetInstance().CanServiceQueue(DirectStorageQueueKind::Gpu); }

	bool PrimeFile(const std::wstring& path) override { return DirectStorageManager::GetInstance().PrimeFileHandle(path).success; }

	modules::FileReadTicket SubmitGpuReads(std::span<const modules::FileReadBatchEntry> entries, modules::FileReadFencePoint after,
		modules::FileReadFencePoint completion, std::vector<bool>& outAccepted, std::string* outMessage) override {
		// Reserved up front: the batch entries point into these.
		std::vector<std::wstring> paths;
		std::vector<std::vector<DirectStorageBufferRegionCopy>> regions;
		std::vector<DirectStorageBufferUploadBatchEntry> batch;
		paths.reserve(entries.size());
		regions.reserve(entries.size());
		batch.reserve(entries.size());
		for (const auto& entry : entries) {
			paths.emplace_back(entry.path);
			auto& copies = regions.emplace_back();
			copies.reserve(entry.regions.size());
			for (const auto& region : entry.regions) {
				DirectStorageBufferRegionCopy copy{};
				copy.sourceOffset = region.fileOffset;
				copy.sourceSizeBytes = region.sizeBytes;
				copy.uncompressedSizeBytes = region.sizeBytes;
				copy.destinationResource = region.destination;
				copy.destinationOffset = region.destinationOffset;
				copies.push_back(copy);
			}
			batch.push_back({ &paths.back(), &copies });
		}
		DirectStorageAsyncRequestHandle handle = DirectStorageManager::GetInstance().EnqueueUploadBufferRegionBatchAfterFence(
			batch,
			DirectStorageFencePoint{ after.timeline, after.value },
			DirectStorageFenceWaitMode::BeforeGpuWork,
			DirectStorageFencePoint{ completion.timeline, completion.value },
			outAccepted,
			outMessage);
		if (!handle.IsValid()) return {};
		return modules::FileReadTicket(std::make_shared<const DirectStorageAsyncRequestHandle>(std::move(handle)));
	}

	modules::FileReadStatus Poll(const modules::FileReadTicket& ticket) const override {
		const DirectStorageAsyncRequestStatus status = DirectStorageManager::GetInstance().PollRequest(Handle(ticket));
		modules::FileReadStatus out;
		switch (status.state) {
		case DirectStorageAsyncRequestState::Pending: out.state = modules::FileReadState::Pending; break;
		case DirectStorageAsyncRequestState::Ready: out.state = modules::FileReadState::Ready; break;
		case DirectStorageAsyncRequestState::Failed: out.state = modules::FileReadState::Failed; break;
		case DirectStorageAsyncRequestState::Invalid:
		default: out.state = modules::FileReadState::Invalid; break;
		}
		out.message = status.message;
		return out;
	}

	bool Wait(std::span<const modules::FileReadTicket> tickets, std::string* outMessage) const override {
		std::vector<DirectStorageAsyncRequestHandle> handles;
		handles.reserve(tickets.size());
		for (const auto& ticket : tickets) handles.push_back(Handle(ticket));
		return DirectStorageManager::GetInstance().WaitForRequests(handles, outMessage);
	}

	bool CanReadToMemory() const override {
		return DirectStorageManager::GetInstance().CanServiceQueue(DirectStorageQueueKind::SystemMemory);
	}

	bool ReadToMemory(std::wstring_view path, std::span<const modules::FileMemoryReadRegion> regions, std::string* outMessage) override {
		if (outMessage) outMessage->clear();
		const std::wstring filePath(path);
		auto& manager = DirectStorageManager::GetInstance();
		for (const auto& region : regions) {
			if (region.destination == nullptr) {
				if (outMessage) *outMessage = "memory read region has no destination";
				return false;
			}
			if (!manager.ReadFileRegionToMemory(filePath, region.fileOffset, region.sizeBytes, *region.destination, outMessage)) {
				return false;
			}
		}
		return true;
	}

private:
	static DirectStorageAsyncRequestHandle Handle(const modules::FileReadTicket& ticket) {
		const auto* handle = static_cast<const DirectStorageAsyncRequestHandle*>(ticket.State().get());
		return handle ? *handle : DirectStorageAsyncRequestHandle{};
	}
};

template<org::modules::ModuleService T>
bool IsService(std::string_view id) {
	return id == T::kId;
}

// The live hosts, for DrawAllModuleHostDebugPanels. A host leaves in its destructor, which waits for a draw in progress.
struct LiveHosts {
	std::mutex mutex;
	std::vector<const BrModuleHost*> hosts;
};
LiveHosts& GetLiveHosts() {
	static LiveHosts live;
	return live;
}

} // namespace

org::modules::IFileReadService& GetDirectStorageFileReadService() {
	static BrFileReadService service;
	return service;
}

org::modules::IModulePipelineService& GetPipelineService() {
	static BrPipelineService service;
	return service;
}

struct BrModuleHost::Impl {
	explicit Impl(BrModuleHostDesc desc) : readback(std::move(desc.resolveGraphResource)) {
		if (desc.commands) commands = std::make_unique<BrCommandService>(*desc.commands);
	}

	// The render device exists once the renderer initialized: device info is offered from the first query after that.
	modules::IDeviceInfoService* DeviceInfo() {
		std::scoped_lock lock(deviceMutex);
		if (!deviceInfo) {
			const rhi::Device device = br::extensions::GetRenderDevice();
			if (device) deviceInfo = std::make_unique<modules::DefaultDeviceInfoService>(modules::QueryDeviceInfo(device));
		}
		return deviceInfo.get();
	}

	BrSettingsService settings;
	std::unique_ptr<BrCommandService> commands;
	BrReadbackService readback;
	modules::DefaultDebugPanelService panels;
	// The process-wide service (GetPipelineService), so CLod with and without a host shares one pipeline cache.
	BrUpscalerHintsService upscaler;
	BrShaderInterfaceService shaderInterfaces;
	BrTelemetryService telemetry;
	std::mutex deviceMutex;
	std::unique_ptr<modules::DefaultDeviceInfoService> deviceInfo;
};

BrModuleHost::BrModuleHost(BrModuleHostDesc desc) : m_impl(std::make_unique<Impl>(std::move(desc))) {
	// Before the host registers its modules' shader interfaces, which serve "ORGModuleServices/" from their own copies only
	// when the prefix is free.
	br::RegisterRendererShaderIncludePrefixes();
	// The materials module's surface contributor interface (ORGMaterials/SurfaceContract.h, materials.surface.write): every writer
	// of the canonical surface outside material evaluation declares it and includes the module's MaterialsWriteSurface.
	// Its resources carry BasicRenderer's surface names (Builtin::Surface; per host, not process-wide).
	::org::materials::surface::RegisterShaderInterfaces(m_impl->shaderInterfaces, br::render::BrSurfaceHostNaming());
	auto& live = GetLiveHosts();
	std::scoped_lock lock(live.mutex);
	live.hosts.push_back(this);
}

BrModuleHost::~BrModuleHost() {
	auto& live = GetLiveHosts();
	std::scoped_lock lock(live.mutex);
	std::erase(live.hosts, this);
}

void DrawAllModuleHostDebugPanels(const std::function<void(const std::string& name, const std::function<void()>& draw)>& drawPanel) {
	if (!drawPanel) return;
	auto& live = GetLiveHosts();
	std::scoped_lock lock(live.mutex);
	for (const auto* host : live.hosts) host->DrawDebugPanels(drawPanel);
}

void* BrModuleHost::QueryService(std::string_view id) {
	using namespace org::modules;
	if (IsService<ISettingsService>(id)) return static_cast<ISettingsService*>(&m_impl->settings);
	if (IsService<ICommandService>(id)) return m_impl->commands ? static_cast<ICommandService*>(m_impl->commands.get()) : nullptr;
	if (IsService<IReadbackService>(id)) return static_cast<IReadbackService*>(&m_impl->readback);
	if (IsService<IDebugPanelService>(id)) return static_cast<IDebugPanelService*>(&m_impl->panels);
	if (IsService<IDeviceInfoService>(id)) return m_impl->DeviceInfo();
	if (IsService<IModulePipelineService>(id)) return &GetPipelineService();
	if (IsService<IUpscalerHintsService>(id)) return static_cast<IUpscalerHintsService*>(&m_impl->upscaler);
	if (IsService<IShaderInterfaceService>(id)) return static_cast<IShaderInterfaceService*>(&m_impl->shaderInterfaces);
	if (IsService<ITelemetryService>(id)) return static_cast<ITelemetryService*>(&m_impl->telemetry);
	if (IsService<IFileReadService>(id)) return static_cast<IFileReadService*>(&GetDirectStorageFileReadService());
	if (IsService<ITextureService>(id)) return GetModuleTextureService();
	// The renderer's, over its state graph (BrModulePublicationService), once the renderer made it.
	if (IsService<IModulePublicationService>(id)) {
		const auto service = br::render::GetModulePublicationService();
		return service ? static_cast<IModulePublicationService*>(service.get()) : nullptr;
	}
	return nullptr;
}

void BrModuleHost::DrawDebugPanels(
	const std::function<void(const std::string& name, const std::function<void()>& draw)>& drawPanel) const {
	m_impl->panels.DrawPanels(drawPanel);
}

size_t BrModuleHost::DebugPanelCount() const {
	return m_impl->panels.PanelCount();
}

} // namespace br
