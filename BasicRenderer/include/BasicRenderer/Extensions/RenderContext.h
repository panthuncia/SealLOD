#pragma once

#include <rhi.h>
#include "Render/DescriptorHeap.h"
#include "Resources/PixelBuffer.h"
#include <memory>
#include <span>
#include <vector>

#include "BasicRenderer/Scene/Components.h"
#include "BasicRenderer/Scene/RendererComponents.h"
#include "BasicRenderer/Scene/SceneFrameSnapshot.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include "BasicRenderer/Pipeline/RasterBucketFlags.h"
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include "BasicRenderer/Streaming/ViewStateArtifacts.h"
#include "BasicRenderer/Streaming/LightStateArtifacts.h"
#include <BasicRenderer/Streaming/PoseState.h>
#include "BasicRenderer/Extensions/WindPaletteService.h"
#include "BasicRenderer/Extensions/EnvironmentWorkService.h"
#include <BasicRenderer/Diagnostics/MaterialTextureStreamingStats.h>
#include "BasicRenderer/Extensions/ShaderBuffers.h"

namespace org { class PixelBuffer; }
template<class T> class DynamicStructuredBuffer;
class SortedUnsignedIntBuffer;
struct PreparedImGuiDrawData;

namespace org::clod {
class ICLodRayTracingScene;
}
namespace br::render { struct MovedObjectRows; }

using PreparedViewFrameData = br::render::PreparedViewFrameData;

using PreparedActiveDrawEntry = br::render::PublishedActiveSkinnedPlacement;

struct ProceduralWindFrameSettings {
	float displacementScale = 0.0f;
	float innerRadius = 0.0f;
	float outerRadius = 0.0f;
	std::vector<float> skeletonLodQualityCurve;
	float skeletonLodStaticCutoff = 0.0f;
	float skeletonLodHysteresis = 0.0f;
	int32_t forcedSkeletonLod = -1;
	float skeletonLodCapacityTarget = 0.95f;
	float skeletonLodLateReserve = 0.10f;
	bool occlusionCullingEnabled = true;
};

// How analytic lights are shadowed. Shaders read it from GetRootShadowingMode() as SHADOWING_MODE_* (shaders/Common/defines.h).
// It follows the pipeline recipe: VirtualShadowMaps when ClusterLodShadowTechnique is in it, StochasticRayTraced when
// StochasticDirectLightingTechnique is too and the device can trace clusters (docs/stochastic_lighting.md).
enum class ShadowingMode : uint32_t {
	None = 0,
	VirtualShadowMaps = 1, // The sun and the budgeted local lights through the virtual shadow map.
	StochasticRayTraced = 2, // Every light, the sun included, sampled stochastically and shadowed by traced rays; no shadow map.
};

// Which screen-space ambient occlusion lighting reads. Shaders read it from GetRootScreenSpaceAOMode() as
// SCREEN_SPACE_AO_MODE_* (shaders/Common/defines.h). Off unless enableGTAO is on (GtaoTechnique is in the recipe); the
// ambientOcclusionTechnique setting picks the technique.
enum class ScreenSpaceAOMode : uint32_t {
	Off = 0,
	XeGTAO = 1, // Builtin::GTAO::OutputAOTerm: visibility only.
	CORTAO = 2, // Cortao::OutputAO (Plugins/CORTAO): world-space bent normal and visibility.
};

struct LightingFrameSettings {
	bool imageBasedLightingEnabled = true;
	bool punctualLightingEnabled = true;
	ShadowingMode shadowingMode = ShadowingMode::None;
	ScreenSpaceAOMode screenSpaceAOMode = ScreenSpaceAOMode::Off;
	bool clusteredLightingEnabled = true;
};

struct RenderContext {
	std::shared_ptr<const br::render::PublishedRendererState> publishedRendererState;
	std::shared_ptr<const br::render::PublishedManifestLease> publishedManifestLease;
	Components::DrawStats drawStats;
	MaterialTextureStreamingStats materialTextureStreamingStats{};
	br::render::EnvironmentWorkServices environmentWork;
	uint64_t environmentRevision = 0; // As UpdateContext::environmentRevision.
	std::shared_ptr<org::clod::ICLodRayTracingScene> clodRayTracingSystem;
	std::shared_ptr<const br::render::PreparedViewFamilyState> viewFamily;
	std::shared_ptr<const br::render::PublishedLightTableState> lightTables;
	std::shared_ptr<const br::render::PublishedPoseState> poses;
	// Deep-copied at frame acceptance. Preparation and recording never consult
	// ImGui's mutable global draw lists.
	std::shared_ptr<const PreparedImGuiDrawData> uiDrawData;
	// Owner-thread snapshot used by delayed typed/transitioning packets. A
	// recording worker must not enumerate the live ViewManager container.
	uint32_t preparedRasterBucketCount = 0;
	std::vector<uint32_t> preparedRasterBucketFlags; // MaterialRasterFlags, as CLod takes them
	unsigned int outputType = 0;
	unsigned int tonemapType = 0;
	DirectX::XMUINT3 lightClusterSize{}; // The light grid: tiles across, tiles down, depth slices (MakeLightGridShape).
	LightingFrameSettings lighting;
	ProceduralWindFrameSettings proceduralWind;

	Components::Camera primaryCamera;
	Components::DepthMap primaryDepthMap;
	uint64_t primaryViewID = 0;
	bool hasPrimaryCamera = false;
    rhi::DescriptorHeap textureDescriptorHeap;
	rhi::DescriptorHeap samplerDescriptorHeap;
	rhi::DescriptorHeap rtvHeap;
    UINT rtvDescriptorSize;
	UINT dsvDescriptorSize;
	// Stable CPU/GPU ownership slot selected when the logical frame is accepted.
	// frameIndex remains a compatibility alias while passes migrate.
	UINT frameSlot = 0;
	// Selected only for presentation/submission; it is not an ownership slot.
	UINT swapchainImageIndex = UINT_MAX;
    UINT frameIndex = 0;
	uint64_t frameNumber = 0;
	UINT64 frameFenceValue;
    DirectX::XMUINT2 renderResolution;
	DirectX::XMUINT2 outputResolution;
    unsigned int globalPSOFlags;
	bool rayTracedReflectionsEnabled = false;
	bool clodRayTracingSupported = false;
	float deltaTime;
	br::render::SceneOverlapStatus sceneOverlapStatus;

	std::span<const PreparedViewFrameData> Views() const noexcept {
		return viewFamily ? std::span<const PreparedViewFrameData>(viewFamily->views)
			: std::span<const PreparedViewFrameData>{};
	}
	uint32_t ViewCameraBufferSize() const noexcept {
		return viewFamily ? viewFamily->cameraBufferSize : 0u;
	}
	uint64_t ViewResourceLayoutRevision() const noexcept {
		return viewFamily ? viewFamily->resourceLayoutRevision : 0u;
	}
};

struct UpdateContext {
	std::shared_ptr<const br::render::PublishedRendererState> publishedRendererState;
	std::shared_ptr<const br::render::PublishedManifestLease> publishedManifestLease;
	// The rows of publishedRendererState's object buffers that objects moved since those versions were built, which the frame copies
	// over them before any pass reads them. Null when there are none.
	std::shared_ptr<const br::render::MovedObjectRows> movedObjectRows;
	Components::DrawStats drawStats;
	MaterialTextureStreamingStats materialTextureStreamingStats{};
	br::render::EnvironmentWorkServices environmentWork;
	// Changes whenever what the active environment shows may have: another environment, or its conversion or spherical
	// harmonics (and bright cone) work accepted or submitted. An accumulating reference restarts on it (PathTracePass).
	uint64_t environmentRevision = 0;
	// Ordered ray-tracing build/trace service. The typed reflections pass captures
	// all resource and program ownership before invoking it on a recording worker.
	std::shared_ptr<org::clod::ICLodRayTracingScene> clodRayTracingSystem;
	std::shared_ptr<const br::render::PreparedViewFamilyState> viewFamily;
	std::shared_ptr<const br::render::PublishedLightTableState> lightTables;
	std::shared_ptr<const br::render::PublishedPoseState> poses;
	// Immutable logical-frame material-bucket snapshot. Pass Update/Prepare
	// must use this rather than racing the live manager between phases.
	uint32_t preparedRasterBucketCount = 0;
	std::vector<uint32_t> preparedRasterBucketFlags; // MaterialRasterFlags, as CLod takes them
	// Generation/frame-selected configuration. Worker preparation must not
	// consult SettingsManager after the frame has been accepted.
	unsigned int outputType = 0;
	unsigned int tonemapType = 0;
	DirectX::XMUINT3 lightClusterSize{}; // The light grid: tiles across, tiles down, depth slices (MakeLightGridShape).
	LightingFrameSettings lighting;
	ProceduralWindFrameSettings proceduralWind;
	std::shared_ptr<br::render::IWindPaletteService> windPaletteService;
	// By skinning slot, the largest displacement bound of the mesh templates that use it, object units (0 past the end). Null: none.
	std::shared_ptr<const std::vector<float>> skinDisplacementBounds;
	rhi::DescriptorHeap textureDescriptorHeap;
	rhi::DescriptorHeap samplerDescriptorHeap;
	rhi::DescriptorHeapHandle rtvHeap{};

	Components::Camera primaryCamera;
	uint64_t primaryViewID = 0;
	bool hasPrimaryCamera = false;
	UINT frameSlot = 0;
	UINT frameIndex = 0;
	UINT64 frameFenceValue = 0;
	uint64_t frameNumber = 0;
	DirectX::XMUINT2 renderResolution{};
	DirectX::XMUINT2 outputResolution{};
	unsigned int globalPSOFlags = 0;
	float deltaTime = 0.0f;
	// A staged recording's stand-in frame (FrameBuildJob::stagedRuns): the run of the new graph it stands for, 0 for its first.
	// UINT32_MAX in a frame's own context. A pass whose frame data depends on its own earlier runs (a history kept since the
	// last frame) takes it from this in TakeFrameValues: it has no earlier runs when staged.
	uint32_t stagedRun = UINT32_MAX;

	std::span<const PreparedViewFrameData> Views() const noexcept {
		return viewFamily ? std::span<const PreparedViewFrameData>(viewFamily->views)
			: std::span<const PreparedViewFrameData>{};
	}
	uint32_t ViewCameraBufferSize() const noexcept {
		return viewFamily ? viewFamily->cameraBufferSize : 0u;
	}
	uint64_t ViewResourceLayoutRevision() const noexcept {
		return viewFamily ? viewFamily->resourceLayoutRevision : 0u;
	}
};

namespace br::render {
// Inside a frame-graph build: the update values of the last frame before it started (FrameBuildInputs::lastUpdate), or
// null (outside a build, before any frame, or when the views' resources changed since). A pass whose declaration follows
// what its Update reads (the views, the published state) makes its first declaration from these, so the new graph's
// first frame finds the declaration it would have made and need not build again before it runs. Build thread only.
const UpdateContext* BuildUpdateContext() noexcept;
}
