#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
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

	// CLodViewInput carries the camera in the contract's layout, which is CameraInfo's field for field, so the two convert
	// by copying bytes.
	static_assert(sizeof(CameraInfo) == sizeof(org::modules::scene::Camera));
	static_assert(alignof(CameraInfo) == alignof(org::modules::scene::Camera));
	static_assert(offsetof(CameraInfo, view) == offsetof(org::modules::scene::Camera, view));
	static_assert(offsetof(CameraInfo, jitteredProjection) == offsetof(org::modules::scene::Camera, jitteredProjection));
	static_assert(offsetof(CameraInfo, viewProjection) == offsetof(org::modules::scene::Camera, viewProjection));
	static_assert(offsetof(CameraInfo, prevView) == offsetof(org::modules::scene::Camera, prevView));
	static_assert(offsetof(CameraInfo, prevUnjitteredProjection) == offsetof(org::modules::scene::Camera, prevUnjitteredProjection));
	static_assert(offsetof(CameraInfo, unjitteredProjection) == offsetof(org::modules::scene::Camera, unjitteredProjection));
	static_assert(offsetof(CameraInfo, clippingPlanes) == offsetof(org::modules::scene::Camera, clippingPlanes));
	static_assert(offsetof(CameraInfo, fov) == offsetof(org::modules::scene::Camera, fov));
	static_assert(offsetof(CameraInfo, depthBufferArrayIndex) == offsetof(org::modules::scene::Camera, depthBufferArrayIndex));
	static_assert(offsetof(CameraInfo, isOrtho) == offsetof(org::modules::scene::Camera, isOrtho));
	static_assert(offsetof(CameraInfo, uvScaleToNextPowerOfTwo) == offsetof(org::modules::scene::Camera, uvScaleToNextPowerOfTwo));
	static_assert(offsetof(CameraInfo, lodResY) == offsetof(org::modules::scene::Camera, lodResY));

	// Back to BasicRenderer's camera, for pass code that works on CameraInfo and XMMATRIX.
	inline CameraInfo AsCameraInfo(const org::modules::scene::Camera& camera) {
		CameraInfo result;
		std::memcpy(&result, &camera, sizeof(CameraInfo));
		return result;
	}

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
