#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <ORGModuleServices/Modules/SceneContracts.h>

#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodSceneInput.h"
#include "BasicRenderer/Pipeline/RenderPhase.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include "BasicRenderer/Streaming/ViewStateArtifacts.h"

// BasicRenderer's side of CLod's scene input contract (CLodSceneInput.h): its prepared views as CLodViewInputs, and its
// published indirect workloads as CLod draw lists.
namespace br::render {

	// CLodViewInput carries the camera in the contract's layout, which is CameraInfo's field for field (CLod checks each field:
	// VirtualGeometry/GraphIntegration/CLodCamera.h), so the two convert by copying bytes.
	static_assert(sizeof(CameraInfo) == sizeof(org::modules::scene::Camera));

	clod::CLodViewInput MakeCLodViewInput(const PreparedViewFrameData& view);
	std::vector<clod::CLodViewInput> MakeCLodViewInputs(std::span<const PreparedViewFrameData> views);

	// The draw lists of one published renderer state (its indirect workloads), as culling read them before the contract.
	class BrCLodSceneSource final : public clod::ICLodSceneSource {
	public:
		explicit BrCLodSceneSource(std::shared_ptr<const PublishedRendererState> rendererState);

		bool ReadFrame(clod::CLodSceneFrame& out) const override;
		void FindDrawLists(uint64_t viewId, const RenderPhase& phase, bool clodOnly, std::vector<clod::CLodDrawList>& out) const override;

	private:
		std::shared_ptr<const PublishedRendererState> m_rendererState;
		std::shared_ptr<const PublishedIndirectState> m_indirect;
	};

} // namespace br::render
