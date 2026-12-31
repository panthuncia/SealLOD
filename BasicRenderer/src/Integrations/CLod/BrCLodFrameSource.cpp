#include "Integrations/CLod/BrCLodFrameSource.h"

#include <memory>
#include <span>
#include <utility>
#include <vector>

// RenderContext.h defines UpdateContext (preparedRasterBucketFlags); BrCLodSceneInputs.h the published
// indirect state.
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Runtime/GraphIntegration/FrameBuild.h"
#include "Runtime/Settings/SettingsManager.h"
#include "BasicRenderer/Streaming/ViewStateArtifacts.h"
#include "Integrations/CLod/BrCLodSceneInputs.h"
#include "Integrations/CLod/Publication/GeometryResidencyStateArtifacts.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

namespace br::render {

	namespace {

		// The view family's CLod views (empty for none).
		org::clod::CLodFrameViews CLodViewsOf(const std::shared_ptr<const PreparedViewFamilyState>& family) {
			if (!family || family->views.empty()) return {};
			return org::clod::CLodFrameViews(std::make_shared<const std::vector<org::clod::CLodViewInput>>(MakeCLodViewInputs(family->views)));
		}

	} // namespace

	static_assert(static_cast<uint32_t>(org::clod::CLodShadowingMode::None) == static_cast<uint32_t>(ShadowingMode::None));
	static_assert(static_cast<uint32_t>(org::clod::CLodShadowingMode::VirtualShadowMaps) == static_cast<uint32_t>(ShadowingMode::VirtualShadowMaps));
	static_assert(static_cast<uint32_t>(org::clod::CLodShadowingMode::StochasticRayTraced) == static_cast<uint32_t>(ShadowingMode::StochasticRayTraced));
	static_assert(org::clod::kCLodNotStaged == UINT32_MAX, "UpdateContext::stagedRun's unstaged value");

	std::shared_ptr<const org::clod::CLodFrame> MakeBrCLodFrame(const std::shared_ptr<const UpdateContext>& owned) {
		if (!owned) return nullptr;
		const UpdateContext& update = *owned;
		auto frame = std::make_shared<org::clod::CLodFrame>();

		auto& scalars = frame->scalars;
		scalars.frameNumber = update.frameNumber;
		scalars.frameSlot = update.frameSlot;
		scalars.deltaTime = update.deltaTime;
		scalars.renderSize = {update.renderResolution.x, update.renderResolution.y};
		scalars.outputSize = {update.outputResolution.x, update.outputResolution.y};
		scalars.primaryViewId = update.primaryViewID;
		scalars.hasPrimaryView = update.hasPrimaryCamera;

		frame->stagedRun = update.stagedRun;
		frame->views = CLodViewsOf(update.viewFamily);
		frame->viewCameraBufferSize = update.ViewCameraBufferSize();

		frame->rasterBucketCount = update.preparedRasterBucketCount;
		// The flags stay in the update, which the frame keeps.
		frame->rasterBucketFlags = update.preparedRasterBucketFlags;
		frame->hostOwner = owned;

		frame->hostPipelineFlags = update.globalPSOFlags;
		// A blended program's forward bucket goes live once AVBOIT shading's pipeline for these flags is built (stage 6).
		SetBrMaterialForwardShadingFlags(static_cast<uint32_t>(update.globalPSOFlags));
		frame->debugMode = update.outputType;
		frame->shadowingMode = static_cast<org::clod::CLodShadowingMode>(update.lighting.shadowingMode);
		frame->punctualLights = update.lighting.punctualLightingEnabled;
		frame->deformationShadowRadius = update.proceduralWind.outerRadius;
		// Without a displacement scale the wind moves nothing (WindFrameSettings::displacementScale).
		frame->deformationAtRest = !(update.proceduralWind.displacementScale > 0.0f);

		if (const auto& tables = update.lightTables) {
			auto lights = std::make_shared<org::clod::CLodShadowLights>();
			lights->directional.reserve(tables->directionalShadows.size());
			for (const auto& light : tables->directionalShadows) {
				org::clod::CLodDirectionalShadowLight& out = lights->directional.emplace_back();
				out.direction[0] = light.direction.x;
				out.direction[1] = light.direction.y;
				out.direction[2] = light.direction.z;
				out.viewIds = light.viewIDs;
			}
			lights->local.reserve(tables->localShadows.size());
			for (const auto& light : tables->localShadows)
				lights->local.push_back({light.lightIndex, light.firstFace, light.viewIDs});
			frame->shadowLights = std::move(lights);
		}

		const auto& published = update.publishedRendererState;
		frame->scene = std::make_shared<const BrCLodSceneSource>(published);
		if (published) {
			if (const auto residency = published->geometryResidency.payload.Get<PublishedGeometryResidencyState>())
				frame->publishedTraversalDepth = residency->maxTraversalDepth;
			frame->drawListIdentity = published->indirectWorkloads.payload.Get<PublishedIndirectState>().get();
		}

		const auto heap = update.textureDescriptorHeap.GetHandle();
		frame->hostResourceHeap = {heap.index, heap.generation};
		frame->hostPublication = published;
		return frame;
	}

	std::shared_ptr<const org::clod::CLodFrame> BrCLodFrameSource::ReadBuildSeed() const {
		const auto* build = CurrentFrameBuild();
		return build ? build->inputs.lastFrames.Get<org::clod::CLodFrame>() : nullptr;
	}

	// The render size the graph is built for. CLod variants are made and gathered inside a frame build, whose input holds the size
	// its settings snapshot also holds as renderResolution (the renderer overrides the snapshot's copy with it), so this is the value
	// the setting read returned. Outside a build, or before the build set its size, the setting as before.
	// (Moved from CLodAlphaVariant.cpp's BuildRenderResolution, which still has its own copy until it reads this.)
	org::clod::CLodRenderSize BrCLodFrameSource::BuildRenderSize() const {
		if (const auto* build = CurrentFrameBuild()) {
			const auto& resolution = build->inputs.renderResolution;
			if (resolution.x != 0u || resolution.y != 0u) {
				return {resolution.x, resolution.y};
			}
		}
		const auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
		return {resolution.x, resolution.y};
	}

	BrCLodFrameSource& DefaultBrCLodFrameSource() {
		static BrCLodFrameSource source;
		return source;
	}

} // namespace br::render
