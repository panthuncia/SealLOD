// MeshIngestBuilder's CLod side. The ingest and its builds are clod::MeshIngest's (CLod/CLodMeshIngest.h); Build() is in
// Mesh.cpp. What is left here is what BasicRenderer gives CLod: its task runner and its skeleton artifact check
// (CLod/CLodBuildHost.h), installed by br::InstallCLodHostServices from every translation unit that includes ClusterLODTypes.h.

#include <BasicRenderer/Assets/ClusterLODTypes.h>
#include <BasicRenderer/Assets/Geometry/VertexLayout.h>
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <CLod/CLodBuildHost.h>

#include "Assets/Cache/Skeleton/SkeletonArtifactValidation.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace {

// BasicRenderer's vertex layout and CLod's build-input layout are one layout.
constexpr bool VertexLayoutsMatch() {
	for (uint32_t flags = 0u; flags < 32u; ++flags) {
		if (MeshVertexLayout::VertexSize(flags) != clod::VertexLayout::VertexSize(flags) ||
			MeshVertexLayout::TangentOffset(flags) != clod::VertexLayout::TangentOffset(flags) ||
			MeshVertexLayout::TexcoordOffset(flags) != clod::VertexLayout::TexcoordOffset(flags) ||
			MeshVertexLayout::ColorOffset(flags) != clod::VertexLayout::ColorOffset(flags)) {
			return false;
		}
	}
	return MeshVertexLayout::PositionOffset == clod::VertexLayout::PositionOffset &&
		MeshVertexLayout::NormalOffset == clod::VertexLayout::NormalOffset &&
		MeshVertexLayout::MaxVertexSize == clod::VertexLayout::MaxVertexSize;
}
static_assert(VertexLayoutsMatch(), "MeshVertexLayout and clod::VertexLayout must describe the same vertex");

// CLod's loops run on TaskSchedulerManager exactly as when CLod called TaskSchedulerManager::ParallelFor itself: in the frame
// arena, nested inside scheduler tasks, and on the calling thread while the scheduler is not initialized.
class BrCLodTaskRunner final : public clod::ITaskRunner {
public:
	void ParallelFor(std::string_view name, std::size_t count, const std::function<void(std::size_t)>& body) override {
		TaskSchedulerManager::GetInstance().ParallelFor(name, count, [&body](std::size_t index) { body(index); });
	}
};

bool ValidateSkeletonReference(const clod::SkeletonReference& reference, std::string* error) {
	return SkeletonArtifactValidation::Validate(reference, error);
}

} // namespace

namespace br {

bool InstallCLodHostServices() noexcept {
	static BrCLodTaskRunner runner;
	clod::SetTaskRunner(&runner);
	clod::SetSkeletonReferenceValidator(&ValidateSkeletonReference);
	return true;
}

} // namespace br
