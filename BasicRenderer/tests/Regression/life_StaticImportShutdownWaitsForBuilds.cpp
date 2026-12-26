// Once StaticImportRuntime::Shutdown has returned, no static import work calls the host's asset source.
// Origin of the expected behaviour: StaticImportRuntime.h, "Shutdown (or destroy it) before the shared state, the asset
// source, the extensions and whatever the hooks reach. Shutdown stops every worker and coordinator task", and "`shared`,
// `assets` and everything the hooks reach must outlive the runtime (or its Shutdown)". A host may therefore free the asset
// source and the runtime as soon as Shutdown returns, with the renderer's state graph still running.
//
// CPU only, no device. The runtime, the graph, the request service and the scheduler are the real ones; the asset source is
// a stub that holds a build inside a call. Everything outlives the graph here, so nothing freed is ever read.
#include "Runtime/Settings/SettingsManager.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include <BasicRenderer/StaticImport/Advanced/StaticImportIdentity.h>
#include <BasicRenderer/StaticImport/Advanced/StaticImportMessages.h>
#include <BasicRenderer/StaticImport/StaticImportRuntime.h>
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <ORGClusterLOD/Runtime/CLodCommon.h>
#include <ORGClusterLOD/Runtime/CLodOptions.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace br::render;
using namespace br::staticimport;
using namespace std::chrono_literals;

namespace {

constexpr int kPass = 0, kBug = 1, kBroken = 2;

bool Control(bool holds, const char* what) {
	std::printf(holds ? "CONTROL ok: %s\n" : "CONTROL BROKEN: %s\n", what);
	std::fflush(stdout);
	return holds;
}

// No asset is ever ready and every asset is unsupported, so a variant build asks for the parts once or more and then fails.
class StubAssets final : public IStaticAssetSource {
public:
	static constexpr std::string_view kHeld = "held.nif";

	void SetReadyRenderableAssetsCallback(ReadyAssetsCallback) override {}
	const std::vector<br::import::RenderableAssetPart>* TryGetReadyParts(std::string_view key, const StaticMaterialVariant&) const override {
		calls.fetch_add(1);
		if (key == kHeld) {
			std::unique_lock lock(m_mutex);
			++m_inside;
			m_changed.notify_all();
			m_changed.wait_for(lock, 20s, [&] { return m_released; });
			lock.unlock();
			if (beforeLeaving) beforeLeaving();
			lock.lock();
			--m_inside;
			m_changed.notify_all();
		}
		return nullptr;
	}
	StaticAssetStatus QueueOrPollRenderableAsset(std::string_view) override { return StaticAssetStatus::Unsupported; }
	StaticAssetStatus PublishRenderableAssetIfReady(std::string_view) override { return StaticAssetStatus::Unsupported; }
	std::size_t PublishReadyRenderableAssets(std::size_t) override { return 0; }
	bool HasReadyRenderableAssets() const override { return false; }
	bool RequestMaterialVariant(std::string_view, const StaticMaterialVariant&) override { return false; }
	bool HasKnownFailure(std::string_view) const override { return false; }
	std::optional<std::string> KnownUnsupportedStaticImportReason(std::string_view) const override { return "the test has no assets"; }

	bool WaitInside() const {
		std::unique_lock lock(m_mutex);
		return m_changed.wait_for(lock, 8s, [&] { return m_inside != 0; });
	}
	bool Inside() const {
		std::scoped_lock lock(m_mutex);
		return m_inside != 0;
	}
	void Release() {
		std::scoped_lock lock(m_mutex);
		m_released = true;
		m_changed.notify_all();
	}

	mutable std::atomic_uint64_t calls{ 0 };
	// Run by the held build after its release, still inside the asset source. Set before the build is requested.
	std::function<void()> beforeLeaving;

private:
	mutable std::mutex m_mutex;
	mutable std::condition_variable m_changed;
	mutable int m_inside = 0;
	bool m_released = false;
};

// What StaticSceneRenderSettings::Capture reads.
void RegisterSettings() {
	auto& settings = SettingsManager::GetInstance();
	settings.registerSetting<bool>(org::clod::CLodDisableReyesRasterizationSettingName, false);
	settings.registerSetting<bool>("enableTerrainReyesDisplacement", false);
	settings.registerSetting<float>("terrainReyesDisplacementScale", 8.0f);
	settings.registerSetting<float>("terrainParallaxFadeEndDistance", 3000.0f);
	settings.registerSetting<org::clod::CLodSoftwareRasterMode>(org::clod::CLodSoftwareRasterModeSettingName, org::clod::CLodSoftwareRasterMode::Compute);
	settings.registerSetting<org::clod::CLodVSMRasterMode>(org::clod::CLodVSMRasterModeSettingName, org::clod::CLodVSMRasterMode::Standard);
	settings.registerSetting<org::clod::CLodTransparencyMode>(org::clod::CLodTransparencyModeSettingName, org::clod::CLodTransparencyMode::Disabled);
}

// The request StaticImportCoordinator makes for a group's variant.
std::optional<ArtifactAddress> RequestVariant(RendererStateRequestService& requests, const StaticImportShared& shared, std::string_view model) {
	auto record = std::make_shared<StaticGroupLifecycleRecord>();
	record->groupID = 1;
	record->descriptor.modelPath = std::string{ model };
	const auto fingerprint = StaticVariantFingerprint(record->descriptor, shared.staticSceneRenderSettings);
	const auto address = StaticVariantArtifactAddress(record->descriptor, shared.staticSceneRenderSettings);
	auto input = std::make_shared<StaticVariantArtifactInput>();
	input->gateID = 1;
	input->fingerprint = fingerprint;
	input->representative = std::move(record);
	if (!requests.Request(address, 1, {}, ArtifactPayload::Make<StaticVariantArtifactInput>(std::move(input)), fingerprint)) return std::nullopt;
	return address;
}

// Failed, or cancelled as a build refused after Shutdown is.
bool WaitEnded(const RendererStateRequestService& requests, ArtifactAddress address, std::chrono::milliseconds limit) {
	const auto deadline = std::chrono::steady_clock::now() + limit;
	while (std::chrono::steady_clock::now() < deadline) {
		const auto readiness = requests.Snapshot(address).readiness;
		if (readiness == ArtifactReadiness::Failed || readiness == ArtifactReadiness::Cancelled) return true;
		std::this_thread::sleep_for(1ms);
	}
	return false;
}

int Check(StubAssets& assets, StaticImportShared& shared, StaticImportRuntime& runtime, RendererStateRequestService& requests) {
	StaticSceneIngestionAccess services;
	services.execution.stateRequests = &requests;
	runtime.AttachServices(services);

	const auto plain = RequestVariant(requests, shared, "plain.nif");
	if (!Control(plain.has_value(), "a variant request is accepted")
		|| !Control(WaitEnded(requests, *plain, 8s), "its build runs to its end")
		|| !Control(assets.calls.load() != 0, "the build asked the asset source")) return kBroken;

	// The held build then waits for another build of the runtime, asked for through a synchronous graph request. Shutdown is
	// waiting by that time, and must neither block that build nor drop it unanswered.
	const auto nestedEnded = std::make_shared<std::atomic_bool>(false);
	assets.beforeLeaving = [nestedEnded, &requests, &shared] {
		const auto nested = RequestVariant(requests, shared, "nested.nif");
		*nestedEnded = nested && WaitEnded(requests, *nested, 5s);
	};
	if (!Control(RequestVariant(requests, shared, StubAssets::kHeld).has_value(), "a second variant request is accepted")
		|| !Control(assets.WaitInside(), "its build is inside the asset source")) return kBroken;

	// A Shutdown that waits for the build cannot return before Release, so running out the wait is the good outcome.
	auto shutdown = std::async(std::launch::async, [&runtime] { runtime.Shutdown(); });
	const bool returned = shutdown.wait_for(2s) == std::future_status::ready;
	const bool insideAfter = returned && assets.Inside();
	assets.Release();
	shutdown.get();

	const auto callsAtShutdown = [&] {
		// The held build may still be on its way out; let it finish, so that what follows counts only new calls.
		const auto deadline = std::chrono::steady_clock::now() + 8s;
		while (assets.Inside() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
		std::this_thread::sleep_for(200ms);
		return assets.calls.load();
	}();
	if (const auto late = RequestVariant(requests, shared, "late.nif")) (void)WaitEnded(requests, *late, 2s);
	const auto lateCalls = assets.calls.load() - callsAtShutdown;

	int result = kPass;
	if (!nestedEnded->load()) {
		std::printf("BUG life-1: expected a build that a running build waits for to end while Shutdown waits, got none within 5 s\n");
		result = kBug;
	}
	if (insideAfter) {
		std::printf("BUG life-1: expected Shutdown to wait for the build inside the asset source, got a return with the build still in it\n");
		result = kBug;
	}
	if (lateCalls != 0) {
		std::printf("BUG life-1: expected no call of the asset source by a build started after Shutdown, got %llu\n",
			static_cast<unsigned long long>(lateCalls));
		result = kBug;
	}
	return result;
}

int Test() {
	RegisterSettings();
	auto& scheduler = br::TaskSchedulerManager::GetInstance();
	br::TaskSchedulerManager::Config config{};
	config.workerCount = 4;
	config.blockingThreadCount = 1;
	config.staticConcurrency = 2;
	config.shaderConcurrency = 1;
	config.reserveRenderCpu = false;
	scheduler.Initialize(config);
	int result = kBroken;
	{
		StubAssets assets;
		StaticImportShared shared;
		StaticImportSettings settings;
		settings.recipeCacheMode = StaticRecipeCacheMode::Off;
		AsyncStateGraph graph(scheduler, "life_StaticImportShutdown");
		RendererStatePublisher publisher(2);
		RendererStateRequestService requests(graph, publisher);
		StaticImportRuntime runtime(shared, settings, assets, StaticImportRuntime::Hooks{});
		try {
			result = Check(assets, shared, runtime, requests);
		} catch (const std::exception& e) {
			std::printf("CONTROL BROKEN: exception: %s\n", e.what());
		}
		// The graph ends before the runtime and the asset source do: no build is left to use them.
		assets.Release();
		requests.Stop();
		graph.Shutdown();
		runtime.Shutdown();
		publisher.Shutdown();
	}
	scheduler.Cleanup();
	return result;
}

} // namespace

int main() {
	try {
		const int result = Test();
		if (result == kPass) std::printf("PASS\n");
		return result;
	} catch (const std::exception& e) {
		std::printf("CONTROL BROKEN: exception: %s\n", e.what());
	}
	return kBroken;
}
