// The object buffers' published state (ObjectManager::PublishDesiredBufferState) after a build that failed: the renderer calls it every
// frame, and the scene's draw records must become ready although nothing in the scene changes. The versions and the root are built by
// producers of the test, one of which fails on request. A failure that lasts is not tried again every frame.
// GPU: creates a D3D12 device and the object buffers; dispatches and draws nothing.
#include "pch.h"

#include "seq_renderer_settings.h" // tests/Regression: a Renderer with its settings and no window or graph

#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Scheduling/TbbTaskService.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "Scene/ECS/RendererECSManager.h"
#include "Scene/Objects/ObjectManager.h"

#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Runtime/IUploadPolicyService.h>
#include <Render/Runtime/UploadPolicyServiceAccess.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <limits>
#include <memory>
#include <thread>

namespace d288 {

using namespace br::render;

constexpr int kNever = 0, kAlways = std::numeric_limits<int>::max();

struct Failures {
	int root = kNever;           // how many of the first builds of the root fail
	std::uint64_t variant = 0;   // and of this buffer's versions
	int buffer = kNever;
};

struct Outcome {
	bool ready = false;     // the newest root is ready
	int failedBuilds = 0;
};

Outcome Frames(const std::shared_ptr<org::runtime::IUploadService>& uploads, Failures failures, std::chrono::milliseconds limit) {
	Outcome outcome;
	AsyncStateGraph graph(br::TaskSchedulerManager::GetInstance(), "d288_ObjectStateFailure");
	RendererStatePublisher publisher(2);
	RendererStateRequestService requests(graph, publisher);
	std::atomic<int> rootBuilds{ 0 }, bufferBuilds{ 0 }, failed{ 0 };
	graph.RegisterProducer(ArtifactKind::BufferVersion, { TaskLane::Streaming, TaskDomain::General, "FakeBufferVersion",
		[&, failures](const ArtifactBuildContext& context) {
			if (context.key.variantID == failures.variant && bufferBuilds.fetch_add(1) < failures.buffer) {
				failed.fetch_add(1);
				return ArtifactBuildResult::Failure("a failed buffer version");
			}
			return ArtifactBuildResult::Ready(ArtifactPayload::Make<int>(std::make_shared<int>(1)));
		} });
	graph.RegisterProducer(ArtifactKind::DrawRecordPage, { TaskLane::Streaming, TaskDomain::General, "FakeObjectBufferState",
		[&, failures](const ArtifactBuildContext& context) {
			if (rootBuilds.fetch_add(1) < failures.root) {
				failed.fetch_add(1);
				return ArtifactBuildResult::Failure("a failed root");
			}
			auto root = std::make_shared<RendererStateFragmentArtifact>();
			root->kind = PublishedFragmentKind::DrawRecords;
			root->fragment.revision = context.revision;
			return ArtifactBuildResult::Ready(ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(root)));
		} });

	const auto objects = ObjectManager::CreateUnique();
	objects->SetRendererStateServices(&requests, uploads, 2);
	const auto deadline = std::chrono::steady_clock::now() + limit;
	while (!outcome.ready && std::chrono::steady_clock::now() < deadline) {
		(void)objects->PublishDesiredBufferState();
		requests.VersionedBuffers().NotifyFrameRetirement();
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		const auto root = objects->DesiredBufferStateHandle();
		outcome.ready = root && requests.Snapshot(root.version).readiness == ArtifactReadiness::GpuReady;
	}
	outcome.failedBuilds = failed.load();
	objects->StopDesiredBufferStatePublish();
	requests.Stop();
	graph.Shutdown();
	publisher.Shutdown();
	return outcome;
}

int Test() {
	_putenv_s("BASICRENDERER_VULKAN_VALIDATION", "0");
	_putenv_s("BASICRENDERER_RHI_BACKEND", "d3d12");
	(void)seq::MakeRenderer(br::pipeline::MakeSarpPipeline());
	auto& devices = br::DeviceManager::GetInstance();
	devices.Initialize();
	if (devices.GetBackend() != rhi::Backend::D3D12) {
		std::printf("SKIPPED: no D3D12 device\n");
		return 77;
	}
	RendererECSManager::GetInstance().Initialize();
	org::BufferBase::ScopedBackingMutation backingMutation;
	const auto runtime = org::Runtime::Create({ .device = devices.GetDevice(), .backend = devices.GetBackend(), .slots = 2u,
		.tasks = std::make_shared<br::TbbTaskService>() });
	runtime->Uploads()->Initialize();
	runtime->Uploads()->SetOwnerThread();
	const auto uploadPolicies = org::runtime::CreateDefaultUploadPolicyService(runtime->Uploads());
	uploadPolicies->Initialize();
	org::runtime::SetActiveUploadPolicyService(uploadPolicies.get());
	br::TaskSchedulerManager::GetInstance().Initialize();
	const std::shared_ptr<org::runtime::IUploadService> uploads = runtime->Uploads();

	using namespace std::chrono_literals;
	if (!seq::Control(Frames(uploads, {}, 5s).ready, "with no failure the state becomes ready")) return seq::kBroken;

	int result = seq::kPass;
	const auto expectReady = [&](Failures failures, const char* what) {
		const auto outcome = Frames(uploads, failures, 5s);
		if (!seq::Control(outcome.failedBuilds > 0, what)) return false;
		if (!outcome.ready) {
			std::printf("BUG d288: %s: expected the state to be built again within 5 s, got none that is ready\n", what);
			result = seq::kBug;
		}
		return true;
	};
	if (!expectReady({ .root = 1 }, "the first root failed")) return seq::kBroken;
	if (!expectReady({ .variant = kObjectDrawRecordVariant, .buffer = 1 }, "the first draw record version failed")) return seq::kBroken;
	if (!expectReady({ .variant = kObjectVisibilityGenerationVariant, .buffer = 1 }, "the first visibility version failed")) return seq::kBroken;
	if (!expectReady({ .variant = kObjectSkinnedPlacementVariant, .buffer = 1 }, "the first skinned placement version failed")) return seq::kBroken;

	// Waits of 250 ms and 500 ms: three builds in the first second, a few more on a slow machine.
	const auto lasting = Frames(uploads, { .root = kAlways }, 1s);
	if (!seq::Control(lasting.failedBuilds > 0 && !lasting.ready, "every root failed")) return seq::kBroken;
	if (lasting.failedBuilds > 4) {
		std::printf("BUG d288: a root that always fails: expected at most 4 builds in a second, got %d\n", lasting.failedBuilds);
		result = seq::kBug;
	}
	return result;
}

} // namespace d288

int main() {
	return seq::Finish(&d288::Test); // Ends the process without the destructors: the renderer never started.
}
