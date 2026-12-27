// posters-F1. The material tables' published state (MaterialManager::CommitGpuVisibleSnapshot) after a build that failed: the renderer
// commits every frame, and a later commit must post a state that becomes ready. Expected as for the object buffers (D288,
// tests/Regression/d288_object_state_failure.cpp) and the geometry tables (tests/Regression/bruse7_geometry_state_failure.cpp).
// The versions and the root are built by producers of the test, one of which fails once, as an allocation without memory does. After the
// failure the rows also change, so this is not D293 (state that recovers with the next change of its source).
// GPU: creates a D3D12 device and small buffers; dispatches and draws nothing.
// Returns 0 pass, 1 bug, 2 broken control or setup, 77 without a D3D12 device.
#include "pch.h"

#include "seq_renderer_settings.h" // tests/Regression: a Renderer with its settings and no window or graph

#include "Integrations/Materials/Store/MaterialManager.h"
#include "Integrations/Materials/Store/MaterialStateArtifacts.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Scheduling/TbbTaskService.h"
#include "Runtime/StateGraph/AsyncStateGraph.h"
#include "Scene/ECS/RendererECSManager.h"

#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include <ORGMaterials/MaterialsModule.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/Runtime/IUploadPolicyService.h>
#include <Render/Runtime/UploadPolicyServiceAccess.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

namespace seq {
struct JournalRowTag { using Type = void (MaterialManager::*)(unsigned int); friend Type Access(JournalRowTag); };
struct MaterialsModuleTag { using Type = std::shared_ptr<::org::materials::Module> MaterialManager::*; friend Type Access(MaterialsModuleTag); };
template struct Expose<JournalRowTag, &MaterialManager::JournalMaterialRow>;
template struct Expose<MaterialsModuleTag, &MaterialManager::m_materialsModule>;
}

namespace posters {

using namespace br::render;

// How many of the first builds fail: of the root, and of the base table's versions.
struct Failures {
	int root = 0;
	int baseTable = 0;
};

struct Outcome {
	bool ready = false; // the newest root is ready
	int failedBuilds = 0;
	int rootBuilds = 0;
};

Outcome Commits(const std::shared_ptr<org::runtime::IUploadService>& uploads, Failures failures, std::chrono::milliseconds limit) {
	Outcome outcome;
	AsyncStateGraph graph(br::TaskSchedulerManager::GetInstance(), "posters_MaterialTableFailure");
	RendererStatePublisher publisher(2);
	RendererStateRequestService requests(graph, publisher);
	std::atomic<int> rootBuilds{ 0 }, baseTableBuilds{ 0 }, failed{ 0 };
	graph.RegisterProducer(ArtifactKind::BufferVersion, { TaskLane::Streaming, TaskDomain::General, "FakeBufferVersion",
		[&, failures](const ArtifactBuildContext& context) {
			if (context.key.variantID == kMaterialBaseTableVariant && baseTableBuilds.fetch_add(1) < failures.baseTable) {
				failed.fetch_add(1);
				return ArtifactBuildResult::Failure("a failed buffer version");
			}
			return ArtifactBuildResult::Ready(ArtifactPayload::Make<int>(std::make_shared<int>(1)));
		} });
	graph.RegisterProducer(ArtifactKind::MaterialTable, { TaskLane::Streaming, TaskDomain::General, "FakeMaterialTable",
		[&, failures](const ArtifactBuildContext& context) {
			if (rootBuilds.fetch_add(1) < failures.root) {
				failed.fetch_add(1);
				return ArtifactBuildResult::Failure("a failed root");
			}
			auto root = std::make_shared<RendererStateFragmentArtifact>();
			root->kind = PublishedFragmentKind::Materials;
			root->fragment.revision = context.revision;
			return ArtifactBuildResult::Ready(ArtifactPayload::Make<RendererStateFragmentArtifact>(std::move(root)));
		} });

	const auto materials = MaterialManager::CreateUnique();
	materials->SetRendererStateServices(&requests, uploads);
	// A module without a host's services: no program table, and no bin to list. A state is committed only with a module.
	(*materials).*Access(seq::MaterialsModuleTag{}) = ::org::materials::Module::Create(nullptr);
	const auto writeRow = [&](unsigned int materialID) {
		((*materials).*Access(seq::JournalRowTag{}))(materials->GetMaterialSlot(materialID));
	};
	writeRow(1u);

	const auto start = std::chrono::steady_clock::now();
	auto nextRow = start;
	unsigned int rows = 1;
	while (!outcome.ready && std::chrono::steady_clock::now() < start + limit) {
		if (failed.load() != 0 && rows < 10u && std::chrono::steady_clock::now() >= nextRow) {
			writeRow(++rows);
			nextRow = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
		}
		(void)materials->CommitGpuVisibleSnapshot(true);
		requests.VersionedBuffers().NotifyFrameRetirement();
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		const ArtifactAddress root{ ArtifactKind::MaterialTable, 0, 0 };
		outcome.ready = materials->DesiredPublishedStateRevision() != 0
			&& requests.Snapshot(root).readiness == ArtifactReadiness::GpuReady;
	}
	outcome.failedBuilds = failed.load();
	outcome.rootBuilds = rootBuilds.load();
	materials->StopAcceptance();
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
	if (!seq::Control(Commits(uploads, {}, 5s).ready, "with no failure the state becomes ready")) return seq::kBroken;

	int result = seq::kPass;
	const auto expectReady = [&](Failures failures, const char* what) {
		const auto outcome = Commits(uploads, failures, 5s);
		if (!seq::Control(outcome.failedBuilds > 0, what)) return false;
		if (!outcome.ready) {
			std::printf("BUG posters-F1: %s: expected a later state to become ready within 5 s of commits and new rows, got none "
				"(%d root builds)\n", what, outcome.rootBuilds);
			result = seq::kBug;
		}
		return true;
	};
	if (!expectReady({ .root = 1 }, "the first root failed")) return seq::kBroken;
	if (!expectReady({ .baseTable = 1 }, "the first version of the base table failed")) return seq::kBroken;
	return result;
}

} // namespace posters

int main() {
	return seq::Finish(&posters::Test); // Ends the process without the destructors: the renderer never started.
}
