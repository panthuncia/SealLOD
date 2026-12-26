// The geometry tables' published state (MeshManager::PublishDesiredBufferState) after a build that failed: what publishes a scene cut
// calls it again and again, and the state must become ready although no table changes. A cut requires this state exactly
// (StaticImportCoordinator.cpp, DesiredBufferStateRequirement), so nothing new is drawn until it is ready. The object buffers' state is
// built again after a failure since D288 (ObjectManager::PublishDesiredBufferState); the expected value here is the same.
// The versions and the root are built by producers of the test, one of which fails once, as an allocation without memory does.
// GPU: creates a D3D12 device and the tables' buffers; dispatches and draws nothing.
// Modelled on tests/Regression/d288_object_state_failure.cpp.
// Returns 0 pass, 1 bug, 2 broken control or setup, 77 without a D3D12 device.
#include "pch.h"

#include "seq_renderer_settings.h" // tests/Regression: a Renderer with its settings and no window or graph

#include "Integrations/CLod/MeshManager.h"
#include "Integrations/CLod/Publication/GeometryResidencyStateArtifacts.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Scheduling/TbbTaskService.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "Scene/ECS/RendererECSManager.h"

#include <BasicRenderer/Extensions/VirtualGeometry/CLodHost.h>
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Runtime/IUploadPolicyService.h>
#include <Render/Runtime/UploadPolicyServiceAccess.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

namespace bruse {

using namespace br::render;

// How many of the first builds fail: of the root, and of the first table's versions (the mesh records, catalog variant 1).
struct Failures {
	int root = 0;
	int meshRecords = 0;
};

struct Outcome {
	bool ready = false; // the newest root is ready
	int failedBuilds = 0;
};

Outcome Cuts(const std::shared_ptr<org::runtime::IUploadService>& uploads, Failures failures, std::chrono::milliseconds limit) {
	Outcome outcome;
	AsyncStateGraph graph(br::TaskSchedulerManager::GetInstance(), "bruse_GeometryStateFailure");
	RendererStatePublisher publisher(2);
	RendererStateRequestService requests(graph, publisher);
	std::atomic<int> rootBuilds{ 0 }, meshRecordBuilds{ 0 }, failed{ 0 };
	RegisterGeometryResidencyStateProducer(graph);
	graph.RegisterProducer(ArtifactKind::BufferVersion, { TaskLane::Streaming, TaskDomain::General, "FakeBufferVersion",
		[&, failures](const ArtifactBuildContext& context) {
			if (context.key.variantID == 1u && meshRecordBuilds.fetch_add(1) < failures.meshRecords) {
				failed.fetch_add(1);
				return ArtifactBuildResult::Failure("a failed buffer version");
			}
			return ArtifactBuildResult::Ready(ArtifactPayload::Make<int>(std::make_shared<int>(1)));
		} });
	graph.RegisterProducer(ArtifactKind::GeometryBufferState, { TaskLane::Streaming, TaskDomain::General, "FakeGeometryBufferState",
		[&, failures](const ArtifactBuildContext& context) {
			if (rootBuilds.fetch_add(1) < failures.root) {
				failed.fetch_add(1);
				return ArtifactBuildResult::Failure("a failed root");
			}
			auto root = std::make_shared<RendererStateFragmentArtifact>();
			root->kind = PublishedFragmentKind::Geometry;
			root->fragment.revision = context.revision;
			return ArtifactBuildResult::Ready(ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(root)));
		} });

	const auto meshes = MeshManager::CreateUnique();
	meshes->SetRendererStateServices(&requests, uploads, 2);
	const auto deadline = std::chrono::steady_clock::now() + limit;
	while (!outcome.ready && std::chrono::steady_clock::now() < deadline) {
		(void)meshes->PublishDesiredBufferState();
		requests.VersionedBuffers().NotifyFrameRetirement();
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		const ArtifactAddress root{ ArtifactKind::GeometryBufferState, 0, 0 };
		outcome.ready = meshes->DesiredBufferStateRequirement().has_value()
			&& requests.Snapshot(root).readiness == ArtifactReadiness::GpuReady;
	}
	outcome.failedBuilds = failed.load();
	meshes->SetRendererStateRequestService(nullptr);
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
	EnsureBrCLodHostServices(); // the geometry store asks CLod's host for the device and the tasks
	const std::shared_ptr<org::runtime::IUploadService> uploads = runtime->Uploads();

	using namespace std::chrono_literals;
	if (!seq::Control(Cuts(uploads, {}, 5s).ready, "with no failure the state becomes ready")) return seq::kBroken;

	int result = seq::kPass;
	const auto expectReady = [&](Failures failures, const char* what) {
		const auto outcome = Cuts(uploads, failures, 5s);
		if (!seq::Control(outcome.failedBuilds > 0, what)) return false;
		if (!outcome.ready) {
			std::printf("BUG bruse-F1: %s: expected the state to be built again within 5 s, got none that is ready\n", what);
			result = seq::kBug;
		}
		return true;
	};
	if (!expectReady({ .root = 1 }, "the first root failed")) return seq::kBroken;
	if (!expectReady({ .meshRecords = 1 }, "the first version of the mesh records failed")) return seq::kBroken;
	return result;
}

} // namespace bruse

int main() {
	return seq::Finish(&bruse::Test); // Ends the process without the destructors: the renderer never started.
}
