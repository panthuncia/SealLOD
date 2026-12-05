#include "VirtualGeometry/Integration/BrCLodSceneInputs.h"

#include <cstring>
#include <utility>

namespace br::render {

	clod::CLodViewInput MakeCLodViewInput(const PreparedViewFrameData& view) {
		clod::CLodViewInput input;
		input.id = view.id;
		input.cameraBufferIndex = view.cameraBufferIndex;
		input.flags = (view.primary ? clod::CLodViewInput::Primary : 0u)
			| (view.shadow ? clod::CLodViewInput::Shadow : 0u)
			| (view.cascade ? clod::CLodViewInput::Cascade : 0u);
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

	std::vector<clod::CLodViewInput> MakeCLodViewInputs(std::span<const PreparedViewFrameData> views) {
		std::vector<clod::CLodViewInput> inputs;
		inputs.reserve(views.size());
		for (const auto& view : views) inputs.push_back(MakeCLodViewInput(view));
		return inputs;
	}

	BrCLodSceneSource::BrCLodSceneSource(std::shared_ptr<const PublishedRendererState> rendererState)
		: m_rendererState(std::move(rendererState))
		, m_indirect(m_rendererState ? m_rendererState->indirectWorkloads.payload.Get<PublishedIndirectState>() : nullptr) {}

	bool BrCLodSceneSource::ReadFrame(clod::CLodSceneFrame& out) const {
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

	void BrCLodSceneSource::FindDrawLists(uint64_t viewId, const RenderPhase& phase, bool clodOnly, std::vector<clod::CLodDrawList>& out) const {
		if (!m_indirect) return;
		for (const auto* workload : m_indirect->Find(viewId, phase, clodOnly)) {
			clod::CLodDrawList list;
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
