#include "Integrations/CLod/BrCLodSceneInputs.h"
#include "BuiltinRenderPasses.h"

#include <cstddef>
#include <cstring>
#include <utility>

namespace br::render {

	// CLodViewInput carries the camera in the contract's layout (org::clod::CLodCamera, org::modules::scene::Camera), which is
	// CameraInfo's field for field, so the two convert by copying bytes.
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

	RenderPhase BrRenderPhaseOf(const org::clod::CLodPhase& phase) {
		if (phase.name == org::clod::kCLodOpaquePhase) return RenderPhase(Engine::Primary::GBufferPass);
		if (phase.name == org::clod::kCLodTransparentPhase) return RenderPhase(Engine::Primary::CLodTransparentPass);
		if (phase.name == org::clod::kCLodShadowPhase) return RenderPhase(Engine::Primary::ShadowMapsPass);
		return RenderPhase(phase.name);
	}

	org::clod::CLodViewInput MakeCLodViewInput(const PreparedViewFrameData& view) {
		org::clod::CLodViewInput input;
		input.id = view.id;
		input.cameraBufferIndex = view.cameraBufferIndex;
		input.flags = (view.primary ? org::clod::CLodViewInput::Primary : 0u)
			| (view.shadow ? org::clod::CLodViewInput::Shadow : 0u)
			| (view.cascade ? org::clod::CLodViewInput::Cascade : 0u)
			| (view.shadow && view.lightType == Components::LightType::Directional ? org::clod::CLodViewInput::DirectionalLight : 0u);
		input.hostLightType = static_cast<uint32_t>(view.lightType);
		std::memcpy(&input.camera, &view.cameraInfo, sizeof(input.camera));
		input.visibility = view.visibilityBuffer;
		input.deepVisibilityHeads = view.deepVisibilityHeadPointers;
		input.linearDepth = view.linearDepthMap;
		// Only a usable selection: a resource whose producing frame ran and whose dependency was not cancelled.
		input.depthHistory = view.depthHistory ? view.depthHistory.resource : nullptr;
		input.depthArrayIndex = view.depthBufferArrayIndex;
		input.vsmPageOffsetX = view.virtualShadowPageOffsetX;
		input.vsmPageOffsetY = view.virtualShadowPageOffsetY;
		return input;
	}

	std::vector<org::clod::CLodViewInput> MakeCLodViewInputs(std::span<const PreparedViewFrameData> views) {
		std::vector<org::clod::CLodViewInput> inputs;
		inputs.reserve(views.size());
		for (const auto& view : views) inputs.push_back(MakeCLodViewInput(view));
		return inputs;
	}

	BrCLodSceneSource::BrCLodSceneSource(std::shared_ptr<const PublishedRendererState> rendererState)
		: m_rendererState(std::move(rendererState))
		, m_indirect(m_rendererState ? m_rendererState->indirectWorkloads.payload.Get<PublishedIndirectState>() : nullptr) {}

	bool BrCLodSceneSource::ReadFrame(org::clod::CLodSceneFrame& out) const {
		if (!m_rendererState) return false;
		out = {};
		out.epoch = m_rendererState->epoch;
		out.indirectRevision = m_rendererState->indirectWorkloads.revision;
		out.drawRecordRevision = m_rendererState->drawRecords.revision;
		if (m_indirect) {
			out.hasVisibilityGenerations = m_indirect->visibilityGenerations != nullptr;
			out.visibilityGenerationsSRVIndex = m_indirect->visibilityGenerationsSRVIndex;
			out.visibilityGenerationCount = m_indirect->visibilityGenerationCount;
		}
		return true;
	}

	void BrCLodSceneSource::FindDrawLists(uint64_t viewId, const org::clod::CLodPhase& phase, bool clodOnly, std::vector<org::clod::CLodDrawList>& out) const {
		if (!m_indirect) return;
		for (const auto* workload : m_indirect->Find(viewId, BrRenderPhaseOf(phase), clodOnly)) {
			org::clod::CLodDrawList list;
			list.viewId = viewId;
			// A workload without its active draw list is stale; CLod skips it with a warning.
			list.stale = !workload || !workload->activeDrawList;
			if (!list.stale) {
				list.activeDrawListSRVIndex = workload->activeDrawListSRVIndex;
				list.count = workload->count;
				list.skinnedShadowCaster = workload->key.skinnedShadowCaster;
			}
			out.push_back(list);
		}
	}

} // namespace br::render
