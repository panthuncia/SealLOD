#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodSceneInput.h"

namespace org { struct IHostExecutionData; }

// BasicRenderer's per-material raster flags (BasicRenderer/Pipeline/RasterBucketFlags.h). Declared opaquely: the frame only
// carries them, and code that reads the bits includes the real header.
enum MaterialRasterFlags : uint32_t;

// What CLod reads from its host per frame, in CLod's own terms. A host publishes one CLodFrame per frame through an
// ICLodFrameSource (CLodHost.h: CLodFrameSource, ReadCLodFrame, ReadCLodBuildSeed); CLod's passes read it instead of the
// host's frame contexts. A frame is immutable once made, so passes on any thread share it.
namespace clod {

	// UpdateContext::stagedRun's value in a frame's own context: the frame is not a staged recording's stand-in.
	inline constexpr uint32_t kCLodNotStaged = UINT32_MAX;

	// A size in pixels.
	struct CLodRenderSize {
		uint32_t width = 0;
		uint32_t height = 0;
		bool operator==(const CLodRenderSize&) const = default;
	};

	// The frame's identity and sizes.
	struct CLodFrameScalars {
		uint64_t frameNumber = 0;       // the logical frame's number (BR: UpdateContext::frameNumber)
		uint32_t frameSlot = 0;         // the CPU/GPU ownership slot the frame was accepted into
		float deltaTime = 0.0f;         // seconds since the previous frame
		CLodRenderSize renderSize;      // the size the scene renders at (before upscaling)
		CLodRenderSize outputSize;      // the size the frame presents at (after upscaling)
		uint64_t primaryViewId = 0;     // the primary camera's view id; meaningful only with hasPrimaryView
		bool hasPrimaryView = false;    // whether the frame has a primary camera
	};

	// How analytic lights are shadowed. The values are BasicRenderer's ShadowingMode's (asserted by its frame source), which
	// shaders read as SHADOWING_MODE_*.
	enum class CLodShadowingMode : uint32_t {
		None = 0,
		VirtualShadowMaps = 1,    // the sun and the budgeted local lights through the virtual shadow map
		StochasticRayTraced = 2,  // the sun through the virtual shadow map; point and spot lights sampled and traced
	};

	// A directional light with virtual shadow map clips. viewIds[i] is clip i's view (a CLodViewInput::id).
	struct CLodDirectionalShadowLight {
		float direction[3] = {0.0f, 0.0f, 0.0f};  // the light's direction, x y z (DirectX::XMFLOAT3 constructs from it)
		std::vector<uint64_t> viewIds;
	};

	// A spot or point light with virtual shadow map faces. viewIds[i] renders face firstFace + i.
	struct CLodLocalShadowLight {
		uint32_t lightIndex = 0;  // the light's row in the host's light table
		uint32_t firstFace = 0;
		std::vector<uint64_t> viewIds;
	};

	// The shadowed lights the host published for the frame, in its order.
	struct CLodShadowLights {
		std::vector<CLodDirectionalShadowLight> directional;
		std::vector<CLodLocalShadowLight> local;
	};

	// The frame's views (CLodViewInput). Converted once per view family and shared by every pass and frame that reads it.
	class CLodFrameViews {
	public:
		CLodFrameViews() = default;
		explicit CLodFrameViews(std::shared_ptr<const std::vector<CLodViewInput>> views) : m_views(std::move(views)) {}

		const CLodViewInput* begin() const { return m_views ? m_views->data() : nullptr; }
		const CLodViewInput* end() const { return m_views ? m_views->data() + m_views->size() : nullptr; }
		size_t size() const { return m_views ? m_views->size() : 0u; }
		bool empty() const { return size() == 0u; }
		// It is a contiguous range too, so it passes to a std::span<const CLodViewInput> parameter as it is.
		std::span<const CLodViewInput> Span() const { return {begin(), size()}; }

	private:
		std::shared_ptr<const std::vector<CLodViewInput>> m_views;
	};

	// The host's shader-visible resource heap as the frame names it (an RHI handle's index and generation), for diagnostics.
	struct CLodHostResourceHeap {
		uint32_t index = 0xFFFFFFFFu;
		uint32_t generation = 0;
	};

	// One frame's host data.
	struct CLodFrame {
		CLodFrameScalars scalars;
		// A staged recording's stand-in frame: the run of the new graph it stands for, 0 for its first. kCLodNotStaged in a
		// frame's own data. A pass whose frame values depend on its own earlier runs takes this in TakeFrameValues.
		uint32_t stagedRun = kCLodNotStaged;
		// The views CLod renders this frame.
		CLodFrameViews views;
		// The host camera buffer's row count (BR: the view family's cameraBufferSize), which sizes per-camera tables; 0 without
		// views.
		uint32_t viewCameraBufferSize = 0;
		// The host's material raster buckets this frame. rasterBucketFlags holds each bucket's flags; it is the host's list as
		// it is, so it may be shorter than rasterBucketCount (check before indexing past its size).
		uint32_t rasterBucketCount = 0;
		std::span<const MaterialRasterFlags> rasterBucketFlags;
		// The host's pipeline-variant flags (BR: globalPSOFlags), passed back to the host's pipeline lookups unchanged.
		uint32_t hostPipelineFlags = 0;
		// How analytic lights are shadowed, and whether punctual lights are lit at all.
		CLodShadowingMode shadowingMode = CLodShadowingMode::None;
		bool punctualLights = true;
		// The world-space distance from the camera within which deformed (skinned, wind-animated) casters animate in shadows
		// (BR: proceduralWind.outerRadius), as the host has it: not clamped.
		float deformationShadowRadius = 0.0f;
		// The shadowed lights; null when the host published no light table for the frame.
		std::shared_ptr<const CLodShadowLights> shadowLights;
		// The frame's scene publication as CLod's draw-list source. Never null in a frame a source made; its ReadFrame returns
		// false while the host has published no scene.
		std::shared_ptr<const ICLodSceneSource> scene;
		// The deepest traversal level the published geometry residency allows; none when nothing is published.
		std::optional<uint32_t> publishedTraversalDepth;
		// Identifies the published draw lists (BR: the indirect-workloads payload): equal pointers mean the same lists. A
		// revision key only, never dereferenced; null when nothing is published.
		const void* drawListIdentity = nullptr;
		// The host's resource heap when the frame was made.
		CLodHostResourceHeap hostResourceHeap;
		// The host's scene publication (BR: PublishedRendererState), for host code that resolves published resources against
		// the frame's own publication. Opaque to CLod; null when nothing is published.
		std::shared_ptr<const void> hostPublication;
		// Keeps the host data the frame points into (rasterBucketFlags) alive as long as the frame.
		std::shared_ptr<const void> hostOwner;
	};

	// How CLod reads its host's frames. Every function is safe to call from any thread.
	class ICLodFrameSource {
	public:
		virtual ~ICLodFrameSource() = default;
		// The frame of a pass's host data (an update, preparation or execution context's hostData); null when there is none or
		// it carries no frame. Repeated reads of the same host data return the same frame while it is in use.
		virtual std::shared_ptr<const CLodFrame> ReadFrame(const org::IHostExecutionData* hostData) const = 0;
		// Inside a frame-graph build: the frame the new graph's first frame is expected to have (the last frame before the build,
		// with its views as they will be then), so a pass declares at Setup what its first Update would. Null outside a build,
		// before any frame, or when the views changed since. Build thread only.
		virtual std::shared_ptr<const CLodFrame> ReadBuildSeed() const = 0;
		// Inside a frame-graph build: the render size the graph is built for. Outside one, the host's current render size.
		virtual CLodRenderSize BuildRenderSize() const = 0;
		// Drops whatever the source caches of past frames (the resources their views keep alive). A graph's CLod extension calls
		// it when it shuts down, so none outlive the renderer; a later read makes them again.
		virtual void ReleaseCachedFrames() const {}
	};

} // namespace clod
