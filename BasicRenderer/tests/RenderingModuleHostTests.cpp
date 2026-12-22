// What the rendering modules do for a host that gives them less, or something else, than BasicRenderer does: no settings service,
// settings registered late, frames of another size than the graph's resources, a light that turns slowly.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>

#include <ORGModuleServices/Modules/DefaultModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/SettingsService.h>

#include <ORGClusterLOD/Runtime/CLodCommon.h>
#include <ORGClusterLOD/Runtime/CLodFrame.h>
#include <ORGClusterLOD/Runtime/CLodHost.h>
#include <ORGClusterLOD/Runtime/CLodPublishedState.h>
#include <ORGClusterLOD/Runtime/CLodSettings.h>
#include <ORGVirtualShadowMaps/VsmLayout.h>
#include <ORGVirtualShadowMaps/VsmLightDirection.h>
#include <ORGVirtualShadowMaps/VsmServices.h>
#include <ORGVirtualShadowMaps/VsmSettingNames.h>
#include <ORGVirtualShadowMaps/VsmSettings.h>

#include "CortaoFrameCheck.h"
#include "StochasticFrameCheck.h"

namespace {

namespace modules = org::modules;

void Require(bool condition, const std::string& message) {
	if (!condition) {
		throw std::runtime_error(message);
	}
}

template <class F>
void RequireThrowNaming(F&& read, const std::string& name) {
	try {
		read();
	} catch (const std::logic_error& e) {
		Require(std::string(e.what()).find(name) != std::string::npos, "the error does not name '" + name + "': " + e.what());
		return;
	}
	Require(false, "reading '" + name + "' did not throw");
}

// Counts the errors logged.
class ErrorCounter final : public spdlog::sinks::base_sink<std::mutex> {
public:
	size_t errors = 0;

protected:
	void sink_it_(const spdlog::details::log_msg& message) override { errors += message.level == spdlog::level::err; }
	void flush_() override {}
};

template <class F>
size_t ErrorsLoggedBy(F&& run) {
	auto sink = std::make_shared<ErrorCounter>();
	auto previous = spdlog::default_logger();
	spdlog::set_default_logger(std::make_shared<spdlog::logger>("test", sink));
	run();
	spdlog::set_default_logger(previous);
	return sink->errors;
}

// ---- The VSM's settings.

void RequireDeclaredVsmDefaults(const org::vsm::Services& services, const std::string& host) {
	for (const auto& desc : org::vsm::MakeSettingDescs()) {
		const bool same = std::visit([&](const auto& value) {
			using T = std::decay_t<decltype(value)>;
			if constexpr (std::is_same_v<T, bool>) {
				return services.GetBool(desc.id) == value;
			} else if constexpr (std::is_same_v<T, int64_t>) {
				return services.GetInt(desc.id) == value;
			} else if constexpr (std::is_same_v<T, double>) {
				return services.GetFloat(desc.id) == value;
			} else {
				return false;
			}
		}, desc.defaultValue);
		Require(same, host + ": '" + desc.id + "' does not read as its declared default");
	}
	const org::vsm::ResolutionSettings resolution = org::vsm::ReadResolutionSettings(services);
	Require(resolution.maxBackingResolution == org::vsm::VsmDefaultBackingResolution && resolution.maxPhysicalPages == 4096u &&
			resolution.lodBias == org::vsm::VsmDefaultDirectionalLodBias && resolution.autoLodBias && resolution.autoLodBiasScale == 1.0f,
		host + ": the resolution settings are not the defaults");
	const org::vsm::ReceiverSettings receiver = org::vsm::ReadReceiverSettings(services);
	Require(receiver.smrtRayCount == org::vsm::VsmDefaultSmrtRayCountDirectional && receiver.receiverTraceEnabled == org::vsm::VsmDefaultReceiverTraceEnabled &&
			receiver.receiverTraceSampleCount == org::vsm::VsmDefaultReceiverTraceSampleCount,
		host + ": the receiver settings are not the defaults");
}

void TestVsmSettings() {
	org::vsm::Services services;
	RequireDeclaredVsmDefaults(services, "no settings service");
	RequireThrowNaming([&] { services.GetInt("vsmNoSuchSetting"); }, "vsmNoSuchSetting");
	RequireThrowNaming([&] { services.GetBool(org::vsm::VsmDirectionalPageRenderBudgetSettingName); }, org::vsm::VsmDirectionalPageRenderBudgetSettingName);

	modules::DefaultSettingsService settings;
	services.settings = &settings;
	RequireDeclaredVsmDefaults(services, "settings not registered");
	Require(org::vsm::RegisterSettings(services) == 0u, "a default host refused a VSM setting");
	RequireDeclaredVsmDefaults(services, "settings registered by the VSM alone");
	Require(settings.SetSetting(org::vsm::VsmDirectionalPageRenderBudgetSettingName, modules::SettingValue{ int64_t{ 7 } }) &&
			settings.SetSetting(org::vsm::VsmSkinnedShadowDynamicClipmapCountOverrideSettingName, modules::SettingValue{ int64_t{ 3 } }),
		"a VSM setting cannot be set");
	Require(services.GetInt(org::vsm::VsmDirectionalPageRenderBudgetSettingName) == 7 && services.GetInt(org::vsm::VsmSkinnedShadowDynamicClipmapCountOverrideSettingName) == 3,
		"a set value is not read");
}

// ---- CLod's settings.

// The settings that CLod's table shares with the VSM, as BasicRenderer has always stored them.
void TestSharedDeclarations() {
	const std::vector<std::pair<std::string, org::clod::CLodSettingDefault>> expected = {
		{ org::vsm::VsmSkinnedShadowDynamicClipmapCountOverrideSettingName, int32_t{ -1 } },
		{ org::vsm::VsmDisableVirtualShadowPageCachingSettingName, false },
		{ org::vsm::VsmDirectionalMaxBackingResolutionSettingName, org::vsm::VsmDefaultBackingResolution },
		{ org::vsm::VsmDirectionalMaxPhysicalPagesSettingName, 4096u },
		{ org::vsm::VsmDirectionalLodBiasSettingName, 1.2f },
		{ org::vsm::VsmDirectionalAutoLodBiasSettingName, true },
		{ org::vsm::VsmDirectionalAutoLodBiasScaleSettingName, 1.0f },
		{ org::vsm::VsmDirectionalPredictiveLodInvalidationSettingName, true },
		{ org::vsm::VsmDirectionalPageRenderBudgetSettingName, 500u },
		{ org::vsm::VsmDirectionalUpgradePageRenderBudgetSettingName, 500u },
		{ org::vsm::VsmUpgradeCooldownFramesSettingName, 8u },
		{ org::vsm::VsmDirectionalReceiverSubpageModeSettingName, 0u },
		{ org::vsm::VsmDirectionalDynamicContentFilterSettingName, false },
		{ org::vsm::VsmDirectionalSourceAngleDegreesSettingName, 6.0f },
		{ org::vsm::VsmLocalMaxFacesSettingName, 24u },
		{ org::vsm::VsmLocalLodBiasSettingName, 0.0f },
		{ org::vsm::VsmLocalMovingLodBiasSettingName, 1.0f },
		{ org::vsm::VsmLocalForceInvalidateSettingName, false },
	};
	const auto declarations = org::clod::MakeCLodSettingDeclarations();
	for (const auto& [name, value] : expected) {
		const auto found = std::find_if(declarations.begin(), declarations.end(), [&](const auto& decl) { return decl.name == name; });
		Require(found != declarations.end(), "CLod's table lost '" + name + "'");
		Require(found->defaultValue == value, "CLod's table changed the type or default of '" + name + "'");
	}
	// The environment's defaults still apply over the VSM's.
	_putenv_s("ORGCLOD_VSM_PAGE_BUDGET", "123");
	const auto overridden = org::clod::MakeCLodSettingDeclarations();
	_putenv_s("ORGCLOD_VSM_PAGE_BUDGET", "");
	const auto budget = std::find_if(overridden.begin(), overridden.end(), [](const auto& decl) { return decl.name == org::vsm::VsmDirectionalPageRenderBudgetSettingName; });
	Require(budget->defaultValue == org::clod::CLodSettingDefault{ 123u }, "ORGCLOD_VSM_PAGE_BUDGET no longer sets the default");
}

class NoPipelines final : public modules::IModulePipelineService {
public:
	bool RegisterShaderRoot(const modules::ShaderRootDesc&) override { return true; }
	modules::ModulePipeline DeclarePipeline(const modules::ComputePipelineDesc&) override { return {}; }
	modules::ModulePipeline DeclarePipeline(const modules::GraphicsPipelineDesc&) override { return {}; }
	modules::ModuleCommandSignature DeclareCommandSignature(const modules::CommandSignatureDesc&) override { return {}; }
};

class NoFrames final : public org::clod::ICLodFrameSource {
public:
	std::shared_ptr<const org::clod::CLodFrame> ReadBuildSeed() const override { return nullptr; }
	org::clod::CLodRenderSize BuildRenderSize() const override { return {}; }
};

class NoTasks final : public org::clod::ICLodTaskRunner {
public:
	std::shared_ptr<org::clod::ICLodTaskScope> CreateScope(std::string_view) override { return nullptr; }
	bool Submit(const std::shared_ptr<org::clod::ICLodTaskScope>&, org::clod::CLodTaskLane, org::clod::CLodTaskKind, std::string_view, org::clod::CLodTask) override { return false; }
	bool SubmitBlockingIo(const std::shared_ptr<org::clod::ICLodTaskScope>&, org::clod::CLodTaskKind, std::string_view, org::clod::CLodTask, org::clod::CLodTaskLane, org::clod::CLodTask) override {
		return false;
	}
	void ParallelFor(std::string_view, size_t, const std::function<void(size_t)>&) override {}
	uint32_t BlockingThreadCount() const noexcept override { return 0; }
};

class NoPublishedState final : public org::clod::ICLodPublishedState {
public:
	std::shared_ptr<org::clod::ICLodNonResidentBitsBinding> BindNonResidentBits(std::shared_ptr<org::Buffer>) const override { return nullptr; }
	void DeclareCullingInputs(org::RenderPassBuilder&, const org::clod::CLodPhase&, bool) const override {}
};

void TestCLodSettings() {
	// As streaming makes it, before anything registered CLod's settings.
	const auto budget = org::clod::CLodIntSettingGetter(org::clod::CLodStreamingCpuUploadBudgetSettingName);
	Require(static_cast<bool>(budget), "a getter made before the setting exists is empty");
	Require(budget() == 500, "the upload budget before registration is not its declared default");
	Require(org::clod::CLodBoolSetting(org::clod::CLodFrustumCullingSettingName) && org::clod::CLodFloatSetting(org::clod::CLodLodErrorPixelsSettingName) == 1.0 &&
			org::clod::CLodEnumSetting<org::clod::CLodCullingBackend>(org::clod::CLodCullingBackendSettingName) == org::clod::CLodCullingBackend::PureCompute,
		"a host without settings does not get CLod's declared defaults");
	RequireThrowNaming([] { org::clod::CLodIntSetting("clodNoSuchSetting"); }, "clodNoSuchSetting");
	RequireThrowNaming([] { org::clod::CLodIntSettingGetter("clodNoSuchSetting"); }, "clodNoSuchSetting");
	RequireThrowNaming([] { org::clod::CLodBoolSetting(org::clod::CLodStreamingCpuUploadBudgetSettingName); }, org::clod::CLodStreamingCpuUploadBudgetSettingName);

	// Installed until exit, as CLod keeps what it is given.
	static NoPipelines pipelines;
	static modules::DefaultModuleHost host;
	host.Provide<modules::IModulePipelineService>(&pipelines);
	org::clod::CLodHostServices services;
	services.moduleHost = &host;
	services.frameSource = std::make_shared<NoFrames>();
	services.taskRunner = std::make_shared<NoTasks>();
	services.device = [] { return rhi::Device{}; };
	services.publishedState = std::make_shared<NoPublishedState>();
	services.rasterBucketTraits = [](uint32_t) { return 0u; };
	org::clod::InstallCLodHostServices(std::move(services));
	Require(budget() == 500, "the upload budget changes when a host is installed");

	Require(org::clod::RegisterCLodSettings(host.Settings()) == 0u, "a default host refused a CLod setting");
	Require(budget() == 500, "the registered upload budget is not its default");
	Require(host.Settings().SetSetting(org::clod::CLodStreamingCpuUploadBudgetSettingName, modules::SettingValue{ int64_t{ 77 } }), "the upload budget cannot be set");
	Require(budget() == 77 && org::clod::CLodIntSetting(org::clod::CLodStreamingCpuUploadBudgetSettingName) == 77, "a getter made before registration ignores later changes");

	// With both modules on one host, the settings they share are one setting.
	org::vsm::Services vsmServices;
	vsmServices.settings = &host.Settings();
	Require(org::vsm::RegisterSettings(vsmServices) == 0u, "the VSM and CLod disagree on a setting they share");
	Require(host.Settings().SetSetting(org::vsm::VsmDirectionalPageRenderBudgetSettingName, modules::SettingValue{ int64_t{ 9 } }) &&
			org::clod::CLodIntSetting(org::vsm::VsmDirectionalPageRenderBudgetSettingName) == 9 && vsmServices.GetInt(org::vsm::VsmDirectionalPageRenderBudgetSettingName) == 9,
		"the VSM and CLod read different values of a setting they share");
}

// ---- Frames of another size than the resources.

void TestCortaoFrameSize() {
	DirectX::XMUINT2 size{ 1920u, 1080u };
	bool posted = true;
	const auto frames = org::cortao::detail::FramesOfSize([&](const org::IHostExecutionData*) -> std::optional<org::cortao::Frame> {
		if (!posted) {
			return std::nullopt;
		}
		org::cortao::Frame frame;
		frame.renderSize = size;
		return frame;
	}, { 1920u, 1080u });
	Require(ErrorsLoggedBy([&] {
		Require(frames(nullptr).has_value(), "CORTAO skips a frame of its size");
		posted = false;
		Require(!frames(nullptr), "CORTAO invents a frame");
		posted = true;
	}) == 0u, "CORTAO logs an error for a good frame");
	Require(ErrorsLoggedBy([&] {
		for (const DirectX::XMUINT2 other : { DirectX::XMUINT2{ 1920u, 1088u }, DirectX::XMUINT2{ 960u, 1080u }, DirectX::XMUINT2{ 0u, 0u } }) {
			size = other;
			Require(!frames(nullptr), "CORTAO runs on a frame of another size");
		}
		size = { 1920u, 1080u };
		Require(frames(nullptr).has_value(), "CORTAO does not resume");
	}) == 1u, "CORTAO's size error is not logged exactly once");
}

void TestStochasticFrameSize() {
	org::stochasticdi::detail::FrameSizeCheck check;
	check.SetSize(1280u, 720u);
	org::stochasticdi::Frame frame;
	frame.width = 1280u;
	frame.height = 720u;
	Require(ErrorsLoggedBy([&] { Require(check.Accepts(frame), "stochastic lighting skips a frame of its size"); }) == 0u,
		"stochastic lighting logs an error for a good frame");
	Require(ErrorsLoggedBy([&] {
		frame.width = 1281u;
		Require(!check.Accepts(frame) && !check.Accepts(frame), "stochastic lighting runs on a frame of another size");
		frame.width = 1280u;
		Require(check.Accepts(frame), "stochastic lighting does not resume");
	}) == 1u, "stochastic lighting's size error is not logged exactly once");
}

// ---- A sun that turns.

constexpr double kDegree = 3.14159265358979323846 / 180.0;

DirectX::XMFLOAT3 SunAt(double degrees) {
	const double angle = degrees * kDegree;
	return { static_cast<float>(0.6 * std::cos(angle)), static_cast<float>(-std::sin(angle)), static_cast<float>(0.8 * std::cos(angle)) };
}

void TestShadowDirectionHold() {
	const auto degreesApart = [](const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b) { return org::vsm::DirectionAngle(a, b) / kDegree; };
	const auto same = [](const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
	Require(std::abs(degreesApart(SunAt(30.0), SunAt(30.01)) - 0.01) < 1.0e-4, "small angles are not measured accurately");

	// A slow drift, a minute of game time a second or so: 40 degrees at 0.003 a frame.
	constexpr double kFrameDegrees = 0.003;
	constexpr uint32_t kFrames = 13333;
	for (const float step : { 0.25f, 1.0f }) {
		org::vsm::ShadowDirectionHold hold;
		Require(same(org::vsm::HoldShadowDirection(hold, SunAt(20.0), step), SunAt(20.0)), "the first frame does not take the true direction");
		uint32_t steps = 0;
		double worstLag = 0.0;
		DirectX::XMFLOAT3 held = hold.direction;
		for (uint32_t frame = 1; frame <= kFrames; ++frame) {
			const DirectX::XMFLOAT3 sun = SunAt(20.0 + frame * kFrameDegrees);
			const DirectX::XMFLOAT3 shadows = org::vsm::HoldShadowDirection(hold, sun, step);
			if (!same(shadows, held)) {
				++steps;
				Require(same(shadows, sun), "a step does not take the true direction of its moment");
				Require(degreesApart(held, sun) < step + kFrameDegrees * 1.01, "a step comes late");
				held = shadows;
			}
			worstLag = (std::max)(worstLag, degreesApart(shadows, sun));
		}
		Require(worstLag < step, "the shadows lag the sun by the step or more");
		const double expected = kFrames * kFrameDegrees / step;
		Require(std::abs(steps - expected) < 1.0 + expected * 0.02, "the sun's drift takes " + std::to_string(steps) + " steps, not " + std::to_string(expected));
	}

	org::vsm::ShadowDirectionHold hold;
	org::vsm::HoldShadowDirection(hold, SunAt(10.0), 0.25f);
	Require(same(org::vsm::HoldShadowDirection(hold, SunAt(10.2), 0.25f), SunAt(10.0)), "a turn below the step moves the shadows");
	Require(same(org::vsm::HoldShadowDirection(hold, SunAt(70.0), 0.25f), SunAt(70.0)), "a jump is not taken at once");
	const DirectX::XMFLOAT3 opposite{ -hold.direction.x, -hold.direction.y, -hold.direction.z };
	Require(same(org::vsm::HoldShadowDirection(hold, opposite, 0.25f), opposite), "an opposite direction is not taken at once");
	// 0 follows exactly, and so does what is no step; an absurd step is clamped.
	for (const float step : { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN() }) {
		org::vsm::HoldShadowDirection(hold, SunAt(40.0), step);
		Require(same(org::vsm::HoldShadowDirection(hold, SunAt(40.0001), step), SunAt(40.0001)), "a step of 0 does not follow the sun exactly");
	}
	org::vsm::HoldShadowDirection(hold, SunAt(40.0), 0.0f);
	Require(same(org::vsm::HoldShadowDirection(hold, SunAt(55.0), std::numeric_limits<float>::infinity()), SunAt(55.0)), "an endless step holds forever");
	hold = {};
	Require(same(org::vsm::HoldShadowDirection(hold, SunAt(55.1), 0.25f), SunAt(55.1)), "another light does not start over");
}

// The setup pass's decision for a host that does not hold: a cached page never shows the light from another direction. It once
// compared with the previous frame's direction (within 0.8 degrees), so a slow light never started the cache over.
void TestCachedPagesDirection() {
	org::vsm::CachedPagesDirection cached;
	Require(!cached.Changed(SunAt(20.0)), "nothing is cached yet");
	cached.FrameSetUp(SunAt(20.0), true);
	DirectX::XMFLOAT3 pages = SunAt(20.0);
	for (uint32_t frame = 1; frame <= 2000; ++frame) {
		const DirectX::XMFLOAT3 sun = SunAt(20.0 + frame * 0.0003);
		const bool reset = cached.Changed(sun);
		cached.FrameSetUp(sun, reset);
		if (reset) {
			pages = sun;
		}
		Require(org::vsm::DirectionAngle(pages, sun) <= org::vsm::CachedPagesDirection::kNoise, "cached pages show the light from another direction");
	}
	// A still light, with the noise of a transform's last bits, keeps its pages.
	const DirectX::XMFLOAT3 still = SunAt(33.0);
	cached.FrameSetUp(still, true);
	for (uint32_t frame = 0; frame < 100; ++frame) {
		DirectX::XMFLOAT3 noisy = still;
		noisy.x = std::nextafter(noisy.x, frame % 2 ? 1.0f : -1.0f);
		noisy.z = std::nextafter(noisy.z, frame % 3 ? 1.0f : -1.0f);
		Require(!cached.Changed(noisy), "float noise starts the cache over");
		cached.FrameSetUp(noisy, false);
	}
	// A reset for another reason renders every page from that frame's direction.
	cached.FrameSetUp(SunAt(50.0), true);
	Require(!cached.Changed(SunAt(50.0)) && cached.Changed(still), "a reset does not take its frame's direction");
}

} // namespace

int main() {
	try {
		TestVsmSettings();
		TestSharedDeclarations();
		TestCLodSettings();
		TestCortaoFrameSize();
		TestStochasticFrameSize();
		TestShadowDirectionHold();
		TestCachedPagesDirection();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "FAILED: %s\n", e.what());
		return 1;
	}
	std::puts("OK");
	return 0;
}
