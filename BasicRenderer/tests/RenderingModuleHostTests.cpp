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

#include <CLod/Runtime/CLodCommon.h>
#include <CLod/Runtime/CLodFrame.h>
#include <CLod/Runtime/CLodHost.h>
#include <CLod/Runtime/CLodPublishedState.h>
#include <CLod/Runtime/CLodSettings.h>
#include <VSM/VsmLayout.h>
#include <VSM/VsmLightDirection.h>
#include <VSM/VsmServices.h>
#include <VSM/VsmSettingNames.h>
#include <VSM/VsmSettings.h>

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

void RequireDeclaredVsmDefaults(const vsm::Services& services, const std::string& host) {
	for (const auto& desc : vsm::MakeSettingDescs()) {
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
	const vsm::ResolutionSettings resolution = vsm::ReadResolutionSettings(services);
	Require(resolution.maxBackingResolution == VsmDefaultBackingResolution && resolution.maxPhysicalPages == 4096u &&
			resolution.lodBias == VsmDefaultDirectionalLodBias && resolution.autoLodBias && resolution.autoLodBiasScale == 1.0f,
		host + ": the resolution settings are not the defaults");
	const vsm::ReceiverSettings receiver = vsm::ReadReceiverSettings(services);
	Require(receiver.smrtRayCount == VsmDefaultSmrtRayCountDirectional && receiver.receiverTraceEnabled == VsmDefaultReceiverTraceEnabled &&
			receiver.receiverTraceSampleCount == VsmDefaultReceiverTraceSampleCount,
		host + ": the receiver settings are not the defaults");
}

void TestVsmSettings() {
	vsm::Services services;
	RequireDeclaredVsmDefaults(services, "no settings service");
	RequireThrowNaming([&] { services.GetInt("vsmNoSuchSetting"); }, "vsmNoSuchSetting");
	RequireThrowNaming([&] { services.GetBool(VsmDirectionalPageRenderBudgetSettingName); }, VsmDirectionalPageRenderBudgetSettingName);

	modules::DefaultSettingsService settings;
	services.settings = &settings;
	RequireDeclaredVsmDefaults(services, "settings not registered");
	Require(vsm::RegisterSettings(services) == 0u, "a default host refused a VSM setting");
	RequireDeclaredVsmDefaults(services, "settings registered by the VSM alone");
	Require(settings.SetSetting(VsmDirectionalPageRenderBudgetSettingName, modules::SettingValue{ int64_t{ 7 } }) &&
			settings.SetSetting(VsmSkinnedShadowDynamicClipmapCountOverrideSettingName, modules::SettingValue{ int64_t{ 3 } }),
		"a VSM setting cannot be set");
	Require(services.GetInt(VsmDirectionalPageRenderBudgetSettingName) == 7 && services.GetInt(VsmSkinnedShadowDynamicClipmapCountOverrideSettingName) == 3,
		"a set value is not read");
}

// ---- CLod's settings.

// The settings that CLod's table shares with the VSM, as BasicRenderer has always stored them.
void TestSharedDeclarations() {
	const std::vector<std::pair<std::string, clod::CLodSettingDefault>> expected = {
		{ VsmSkinnedShadowDynamicClipmapCountOverrideSettingName, int32_t{ -1 } },
		{ VsmDisableVirtualShadowPageCachingSettingName, false },
		{ VsmDirectionalMaxBackingResolutionSettingName, VsmDefaultBackingResolution },
		{ VsmDirectionalMaxPhysicalPagesSettingName, 4096u },
		{ VsmDirectionalLodBiasSettingName, 1.2f },
		{ VsmDirectionalAutoLodBiasSettingName, true },
		{ VsmDirectionalAutoLodBiasScaleSettingName, 1.0f },
		{ VsmDirectionalPredictiveLodInvalidationSettingName, true },
		{ VsmDirectionalPageRenderBudgetSettingName, 500u },
		{ VsmDirectionalUpgradePageRenderBudgetSettingName, 500u },
		{ VsmUpgradeCooldownFramesSettingName, 8u },
		{ VsmDirectionalReceiverSubpageModeSettingName, 0u },
		{ VsmDirectionalDynamicContentFilterSettingName, false },
		{ VsmDirectionalSourceAngleDegreesSettingName, 6.0f },
		{ VsmLocalMaxFacesSettingName, 24u },
		{ VsmLocalLodBiasSettingName, 0.0f },
		{ VsmLocalMovingLodBiasSettingName, 1.0f },
		{ VsmLocalForceInvalidateSettingName, false },
	};
	const auto declarations = clod::MakeCLodSettingDeclarations();
	for (const auto& [name, value] : expected) {
		const auto found = std::find_if(declarations.begin(), declarations.end(), [&](const auto& decl) { return decl.name == name; });
		Require(found != declarations.end(), "CLod's table lost '" + name + "'");
		Require(found->defaultValue == value, "CLod's table changed the type or default of '" + name + "'");
	}
	// The environment's defaults still apply over the VSM's.
	_putenv_s("SARP_CLOD_VSM_PAGE_BUDGET", "123");
	const auto overridden = clod::MakeCLodSettingDeclarations();
	_putenv_s("SARP_CLOD_VSM_PAGE_BUDGET", "");
	const auto budget = std::find_if(overridden.begin(), overridden.end(), [](const auto& decl) { return decl.name == VsmDirectionalPageRenderBudgetSettingName; });
	Require(budget->defaultValue == clod::CLodSettingDefault{ 123u }, "SARP_CLOD_VSM_PAGE_BUDGET no longer sets the default");
}

class NoPipelines final : public modules::IModulePipelineService {
public:
	bool RegisterShaderRoot(const modules::ShaderRootDesc&) override { return true; }
	modules::ModulePipeline DeclarePipeline(const modules::ComputePipelineDesc&) override { return {}; }
	modules::ModulePipeline DeclarePipeline(const modules::GraphicsPipelineDesc&) override { return {}; }
	modules::ModuleCommandSignature DeclareCommandSignature(const modules::CommandSignatureDesc&) override { return {}; }
};

class NoFrames final : public clod::ICLodFrameSource {
public:
	std::shared_ptr<const clod::CLodFrame> ReadBuildSeed() const override { return nullptr; }
	clod::CLodRenderSize BuildRenderSize() const override { return {}; }
};

class NoTasks final : public clod::ICLodTaskRunner {
public:
	std::shared_ptr<clod::ICLodTaskScope> CreateScope(std::string_view) override { return nullptr; }
	bool Submit(const std::shared_ptr<clod::ICLodTaskScope>&, clod::CLodTaskLane, clod::CLodTaskKind, std::string_view, clod::CLodTask) override { return false; }
	bool SubmitBlockingIo(const std::shared_ptr<clod::ICLodTaskScope>&, clod::CLodTaskKind, std::string_view, clod::CLodTask, clod::CLodTaskLane, clod::CLodTask) override {
		return false;
	}
	void ParallelFor(std::string_view, size_t, const std::function<void(size_t)>&) override {}
	uint32_t BlockingThreadCount() const noexcept override { return 0; }
};

class NoPublishedState final : public clod::ICLodPublishedState {
public:
	std::shared_ptr<clod::ICLodNonResidentBitsBinding> BindNonResidentBits(std::shared_ptr<org::Buffer>) const override { return nullptr; }
	void DeclareCullingInputs(org::RenderPassBuilder&, const clod::CLodPhase&, bool) const override {}
};

void TestCLodSettings() {
	// As streaming makes it, before anything registered CLod's settings.
	const auto budget = clod::CLodIntSettingGetter(CLodStreamingCpuUploadBudgetSettingName);
	Require(static_cast<bool>(budget), "a getter made before the setting exists is empty");
	Require(budget() == 500, "the upload budget before registration is not its declared default");
	Require(clod::CLodBoolSetting(CLodFrustumCullingSettingName) && clod::CLodFloatSetting(CLodLodErrorPixelsSettingName) == 1.0 &&
			clod::CLodEnumSetting<CLodCullingBackend>(CLodCullingBackendSettingName) == CLodCullingBackend::PureCompute,
		"a host without settings does not get CLod's declared defaults");
	RequireThrowNaming([] { clod::CLodIntSetting("clodNoSuchSetting"); }, "clodNoSuchSetting");
	RequireThrowNaming([] { clod::CLodIntSettingGetter("clodNoSuchSetting"); }, "clodNoSuchSetting");
	RequireThrowNaming([] { clod::CLodBoolSetting(CLodStreamingCpuUploadBudgetSettingName); }, CLodStreamingCpuUploadBudgetSettingName);

	// Installed until exit, as CLod keeps what it is given.
	static NoPipelines pipelines;
	static modules::DefaultModuleHost host;
	host.Provide<modules::IModulePipelineService>(&pipelines);
	clod::CLodHostServices services;
	services.moduleHost = &host;
	services.frameSource = std::make_shared<NoFrames>();
	services.taskRunner = std::make_shared<NoTasks>();
	services.device = [] { return rhi::Device{}; };
	services.publishedState = std::make_shared<NoPublishedState>();
	services.rasterBucketTraits = [](uint32_t) { return 0u; };
	clod::InstallCLodHostServices(std::move(services));
	Require(budget() == 500, "the upload budget changes when a host is installed");

	Require(clod::RegisterCLodSettings(host.Settings()) == 0u, "a default host refused a CLod setting");
	Require(budget() == 500, "the registered upload budget is not its default");
	Require(host.Settings().SetSetting(CLodStreamingCpuUploadBudgetSettingName, modules::SettingValue{ int64_t{ 77 } }), "the upload budget cannot be set");
	Require(budget() == 77 && clod::CLodIntSetting(CLodStreamingCpuUploadBudgetSettingName) == 77, "a getter made before registration ignores later changes");

	// With both modules on one host, the settings they share are one setting.
	vsm::Services vsmServices;
	vsmServices.settings = &host.Settings();
	Require(vsm::RegisterSettings(vsmServices) == 0u, "the VSM and CLod disagree on a setting they share");
	Require(host.Settings().SetSetting(VsmDirectionalPageRenderBudgetSettingName, modules::SettingValue{ int64_t{ 9 } }) &&
			clod::CLodIntSetting(VsmDirectionalPageRenderBudgetSettingName) == 9 && vsmServices.GetInt(VsmDirectionalPageRenderBudgetSettingName) == 9,
		"the VSM and CLod read different values of a setting they share");
}

// ---- Frames of another size than the resources.

void TestCortaoFrameSize() {
	DirectX::XMUINT2 size{ 1920u, 1080u };
	bool posted = true;
	const auto frames = cortao::detail::FramesOfSize([&](const org::IHostExecutionData*) -> std::optional<cortao::Frame> {
		if (!posted) {
			return std::nullopt;
		}
		cortao::Frame frame;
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
	stochastic::detail::FrameSizeCheck check;
	check.SetSize(1280u, 720u);
	stochastic::Frame frame;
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
	const auto degreesApart = [](const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b) { return vsm::DirectionAngle(a, b) / kDegree; };
	const auto same = [](const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
	Require(std::abs(degreesApart(SunAt(30.0), SunAt(30.01)) - 0.01) < 1.0e-4, "small angles are not measured accurately");

	// A slow drift, a minute of game time a second or so: 40 degrees at 0.003 a frame.
	constexpr double kFrameDegrees = 0.003;
	constexpr uint32_t kFrames = 13333;
	for (const float step : { 0.25f, 1.0f }) {
		vsm::ShadowDirectionHold hold;
		Require(same(vsm::HoldShadowDirection(hold, SunAt(20.0), step), SunAt(20.0)), "the first frame does not take the true direction");
		uint32_t steps = 0;
		double worstLag = 0.0;
		DirectX::XMFLOAT3 held = hold.direction;
		for (uint32_t frame = 1; frame <= kFrames; ++frame) {
			const DirectX::XMFLOAT3 sun = SunAt(20.0 + frame * kFrameDegrees);
			const DirectX::XMFLOAT3 shadows = vsm::HoldShadowDirection(hold, sun, step);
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

	vsm::ShadowDirectionHold hold;
	vsm::HoldShadowDirection(hold, SunAt(10.0), 0.25f);
	Require(same(vsm::HoldShadowDirection(hold, SunAt(10.2), 0.25f), SunAt(10.0)), "a turn below the step moves the shadows");
	Require(same(vsm::HoldShadowDirection(hold, SunAt(70.0), 0.25f), SunAt(70.0)), "a jump is not taken at once");
	const DirectX::XMFLOAT3 opposite{ -hold.direction.x, -hold.direction.y, -hold.direction.z };
	Require(same(vsm::HoldShadowDirection(hold, opposite, 0.25f), opposite), "an opposite direction is not taken at once");
	// 0 follows exactly, and so does what is no step; an absurd step is clamped.
	for (const float step : { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN() }) {
		vsm::HoldShadowDirection(hold, SunAt(40.0), step);
		Require(same(vsm::HoldShadowDirection(hold, SunAt(40.0001), step), SunAt(40.0001)), "a step of 0 does not follow the sun exactly");
	}
	vsm::HoldShadowDirection(hold, SunAt(40.0), 0.0f);
	Require(same(vsm::HoldShadowDirection(hold, SunAt(55.0), std::numeric_limits<float>::infinity()), SunAt(55.0)), "an endless step holds forever");
	hold = {};
	Require(same(vsm::HoldShadowDirection(hold, SunAt(55.1), 0.25f), SunAt(55.1)), "another light does not start over");
}

// The setup pass's decision for a host that does not hold: a cached page never shows the light from another direction. It once
// compared with the previous frame's direction (within 0.8 degrees), so a slow light never started the cache over.
void TestCachedPagesDirection() {
	vsm::CachedPagesDirection cached;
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
		Require(vsm::DirectionAngle(pages, sun) <= vsm::CachedPagesDirection::kNoise, "cached pages show the light from another direction");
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
