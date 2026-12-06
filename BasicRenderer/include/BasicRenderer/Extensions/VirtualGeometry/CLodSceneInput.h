#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include <ORGModuleServices/Modules/SceneContracts.h>

#include <CLod/Runtime/CLodOptions.h>
#include <CLod/Runtime/CLodPhase.h>

namespace org { class PixelBuffer; }

// What CLod reads from its host each frame, in CLod's own terms: the views it renders and the draw lists its culling walks.
// A host fills these from its scene (BasicRenderer: src/Integrations/CLod/BrCLodSceneInputs.h), so CLod's passes
// never read the host's view manager or published renderer state. The draw lists index CLod's instance table
// (CLodInstances.h): each entry is an instance handle (a row of the host's draw-record buffer) and its visibility generation.
namespace clod {

	// One view CLod renders: a primary camera, or a shadow view (a virtual shadow map clip or face).
	struct CLodViewInput {
		enum Flags : uint32_t {
			Primary = 1u << 0,
			Shadow = 1u << 1,
			Cascade = 1u << 2,
			DirectionalLight = 1u << 3,  // a shadow view of a directional light
		};

		uint64_t id = 0;
		uint32_t cameraBufferIndex = 0;  // the view's row in the host's camera buffer
		uint32_t flags = 0;
		uint32_t hostLightType = 0;      // the host's light type for shadow views, passed through (BR: Components::LightType)
		org::modules::scene::Camera camera{};  // BasicRenderer's CameraInfo layout
		std::shared_ptr<org::PixelBuffer> visibility;
		std::shared_ptr<org::PixelBuffer> deepVisibilityHeads;
		std::shared_ptr<org::PixelBuffer> linearDepth;
		std::shared_ptr<org::PixelBuffer> depthHistory;  // null: no usable history this frame
		int32_t depthArrayIndex = -1;
		// Directional virtual shadow clip views: the unwrapped page-table offsets of the camera's placement.
		int64_t vsmPageOffsetX = 0;
		int64_t vsmPageOffsetY = 0;

		bool IsPrimary() const { return (flags & Primary) != 0; }
		bool IsShadow() const { return (flags & Shadow) != 0; }
		bool IsCascade() const { return (flags & Cascade) != 0; }
		bool IsDirectionalLight() const { return (flags & DirectionalLight) != 0; }
	};

	// A list of draw records culling walks for one view and phase.
	struct CLodDrawList {
		uint64_t viewId = 0;
		uint32_t activeDrawListSRVIndex = 0;
		uint32_t count = 0;
		bool skinnedShadowCaster = false;
		bool stale = false;  // the host has no active draw list behind it (it is skipped with a warning)
	};

	// The scene publication a frame's draw lists belong to.
	struct CLodSceneFrame {
		uint64_t epoch = 0;
		uint64_t indirectRevision = 0;
		uint64_t drawRecordRevision = 0;
		bool hasVisibilityGenerations = false;
		uint32_t visibilityGenerationsSRVIndex = 0;
		uint32_t visibilityGenerationCount = 0;
	};

	class ICLodSceneSource {
	public:
		virtual ~ICLodSceneSource() = default;
		// False when the host has published no scene yet.
		virtual bool ReadFrame(CLodSceneFrame& out) const = 0;
		// Appends the draw lists of viewId for phase; with clodOnly, only lists of CLod geometry. Lists may be empty or stale;
		// PrepareCLodCullingWorkloads skips those.
		virtual void FindDrawLists(uint64_t viewId, const CLodPhase& phase, bool clodOnly, std::vector<CLodDrawList>& out) const = 0;
	};

	// One culling dispatch: a draw list of one view.
	struct CLodCullingWorkload {
		uint32_t viewDataIndex = 0;
		uint32_t activeDrawSetIndicesSRVIndex = 0;
		uint32_t activeDrawCount = 0;
		uint32_t drawRecordVisibilityGenerationSRVIndex = 0;
		uint32_t drawRecordVisibilityGenerationCount = 0;
		uint32_t shadowCasterClass = 0;
		uint32_t dispatchGridX = 0;
		uint32_t dispatchGridY = 1;
		uint32_t dispatchGridZ = 1;
		bool operator==(const CLodCullingWorkload&) const = default;
	};

	// The culling dispatches for views: primary views, or with useShadowCascadeViews the shadow views. Publishes the
	// SARP.Culling.PrimaryCLod.* gauges for primary CLod work, as PrepareCullingWorkloads did.
	std::vector<CLodCullingWorkload> PrepareCLodCullingWorkloads(
		std::span<const CLodViewInput> views,
		const ICLodSceneSource* scene,
		const CLodPhase& renderPhase,
		bool clodOnlyWorkloads,
		bool useShadowCascadeViews,
		CLodRasterOutputKind rasterOutputKind,
		uint32_t threadsPerGroup,
		std::string_view diagnosticName);

} // namespace clod
