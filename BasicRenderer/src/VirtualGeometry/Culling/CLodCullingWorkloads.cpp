#include "BasicRenderer/Extensions/VirtualGeometry/CLodSceneInput.h"

#include <cstdint>
#include <vector>

#include <spdlog/spdlog.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"

namespace clod {

	std::vector<CLodCullingWorkload> PrepareCLodCullingWorkloads(
		std::span<const CLodViewInput> views,
		const ICLodSceneSource* scene,
		const RenderPhase& renderPhase,
		bool clodOnlyWorkloads,
		bool useShadowCascadeViews,
		CLodRasterOutputKind rasterOutputKind,
		uint32_t threadsPerGroup,
		std::string_view diagnosticName) {
		std::vector<CLodCullingWorkload> result;
		// Without a published scene there are no draw lists, and the gauges report epoch and revisions 0.
		CLodSceneFrame frame{};
		const bool hasFrame = scene && scene->ReadFrame(frame);
		std::uint64_t submittedPlacements = 0;
		std::uint64_t submittedWorkloads = 0;

		std::vector<CLodDrawList> lists;
		for (const auto& view : views) {
			// Primary views, or with useShadowCascadeViews every shadow view (the sun's virtual shadow clips and spot and
			// point lights' faces).
			if (useShadowCascadeViews ? !view.IsShadow() : !view.IsPrimary()) continue;

			lists.clear();
			if (hasFrame) scene->FindDrawLists(view.id, renderPhase, clodOnlyWorkloads, lists);
			if (!lists.empty() && !frame.hasVisibilityGenerations) {
				spdlog::error("{}: skipping indirect snapshot without its exact visibility-generation resource", diagnosticName);
				continue;
			}
			for (const auto& list : lists) {
				if (list.stale) {
					spdlog::warn("{}: skipping stale workload without active draw set indices", diagnosticName);
					continue;
				}
				if (list.count == 0) continue;

				result.push_back({
					.viewDataIndex = view.cameraBufferIndex,
					.activeDrawSetIndicesSRVIndex = list.activeDrawListSRVIndex,
					.activeDrawCount = list.count,
					.drawRecordVisibilityGenerationSRVIndex = frame.visibilityGenerationsSRVIndex,
					.drawRecordVisibilityGenerationCount = frame.visibilityGenerationCount,
					.shadowCasterClass = rasterOutputKind == CLodRasterOutputKind::VirtualShadow
						? (list.skinnedShadowCaster ? 2u : 1u)
						: 0u,
					.dispatchGridX = (list.count + threadsPerGroup - 1u) / threadsPerGroup,
				});
				submittedPlacements += list.count;
				++submittedWorkloads;
			}
		}
		// Primary-camera CLOD work is the authoritative CPU-side count entering object culling. Shadow views deliberately
		// duplicate placements and are reported separately by their own passes, so exclude them from this loaded-vs-culled
		// invariant.
		if (!useShadowCascadeViews && clodOnlyWorkloads) {
			br::render::CLodSetGauge("SARP.Culling.PrimaryCLod.SubmittedPlacements", static_cast<std::int64_t>(submittedPlacements));
			br::render::CLodSetGauge("SARP.Culling.PrimaryCLod.SubmittedWorkloads", static_cast<std::int64_t>(submittedWorkloads));
			br::render::CLodSetGauge("SARP.Culling.PrimaryCLod.ManifestEpoch", static_cast<std::int64_t>(frame.epoch));
			br::render::CLodSetGauge("SARP.Culling.PrimaryCLod.IndirectRevision", static_cast<std::int64_t>(frame.indirectRevision));
			br::render::CLodSetGauge("SARP.Culling.PrimaryCLod.DrawRecordRevision", static_cast<std::int64_t>(frame.drawRecordRevision));
		}
		return result;
	}

} // namespace clod
