#include "Integrations/Stochastic/BrStochastic.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <utility>

#include <ORGClusterLOD/Runtime/CLodHost.h>
#include <ORGClusterLOD/Runtime/CLodRayTracing.h>
#include <ORGStochasticDI/StochasticLighting.h>

#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Streaming/LightStateArtifacts.h"
#include "BuiltinResources.h"
#include "Integrations/BrModuleShaderRoots.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Render/PassBuilders.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "Runtime/Settings/SettingsManager.h"
#include <ORGMaterials/ClosureLighting.h>
#include "Integrations/Materials/BrSurfaceNames.h"

namespace br::render {

	namespace {

		static_assert(sizeof(CameraInfo) == sizeof(org::modules::scene::Camera));

		// The per-frame settings' getters, made once.
		struct BrStochasticSettings {
			std::function<bool()> guiding, normalize, paired, mixture, gradient;
			std::function<uint32_t()> samples;
			BrStochasticSettings() {
				auto& settings = SettingsManager::GetInstance();
				guiding = settings.getSettingGetter<bool>("stochasticLightingGuiding");
				normalize = settings.getSettingGetter<bool>("stochasticLightingNormalize");
				paired = settings.getSettingGetter<bool>("stochasticLightingPaired");
				mixture = settings.getSettingGetter<bool>("stochasticLightingMixtureConfidence");
				gradient = settings.getSettingGetter<bool>("stochasticLightingVisibilityGradient");
				samples = settings.getSettingGetter<uint32_t>("stochasticLightingSamplesPerPixel");
			}
		};

		uint64_t Fnv(uint64_t hash, const void* data, size_t size) {
			const auto* bytes = static_cast<const unsigned char*>(data);
			for (size_t index = 0; index < size; ++index) hash = (hash ^ bytes[index]) * 1099511628211ull;
			return hash;
		}

		// stochastic.lights (shaders/host/stochastic/stochastic_lights.hlsli): the light table, the per-frame lighting constants, the
		// camera (the light grid's slices) and the light grid.
		void DeclareLights(org::PassBuilder& builder) {
			builder.ConstantBuffer(Builtin::PerFrameBuffer);
			builder.ShaderResource(Builtin::CameraBuffer, Builtin::Light::InfoBuffer, Builtin::Light::ActiveLightIndices,
				Builtin::Light::GridCells, Builtin::Light::GridIndices);
		}

		// stochastic.surface (shaders/host/stochastic/stochastic_surface.hlsli): the canonical surface and its OpenPBR shading, as the
		// deferred pass declares them.
		void DeclareSurface(org::PassBuilder& builder) {
			builder.ShaderResource(Builtin::PerMeshBuffer, Builtin::PerMaterialDataBuffer, kPerMaterialCoverageBuffer);
			// The canonical surface and the closure tables: pixels are lit through the shared closure API (stochastic_surface.hlsli).
			::org::materials::DeclareClosureLighting(builder, { .naming = br::render::BrSurfaceHostNaming() });
		}

	} // namespace

	std::unique_ptr<org::IRenderGraphExtension> MakeBrStochasticExtension(std::shared_ptr<org::clod::ICLodRayTracingScene> rayTracing,
		std::shared_ptr<org::ResourceGroup> slabs) {
		auto& settings = SettingsManager::GetInstance();

		org::stochasticdi::Options options;
		if (auto* host = CLodModuleHost()) options.host = host;
		else options.host = &BrDefaultModuleHost();
		options.shaderDirectory = BrModuleShaderDirectory(org::stochasticdi::kShaderPrefix);
		options.renderSize = [] {
			const auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
			return std::array<uint32_t, 2>{ resolution.x, resolution.y };
		};
		// Before deferred shading, which adds the output (ShadowingMode::StochasticRayTraced).
		options.insertPoint = org::ExternalInsertPoint::Before("DeferredShadingPass");
		options.reference = settings.getSettingGetter<bool>("stochasticLightingReference")();
		options.accumulate = settings.getSettingGetter<bool>("stochasticLightingAccumulate")();
		options.denoise = settings.getSettingGetter<bool>("stochasticLightingDenoise")();
		options.downsample = settings.getSettingGetter<uint32_t>("stochasticLightingDownsample")();
		// At full resolution the setting sizes the estimator's buffers (a change of it rebuilds the graph: RendererSettings).
		options.samplesPerPixel = settings.getSettingGetter<uint32_t>("stochasticLightingSamplesPerPixel")();
		// The guide and selection per lighting class (stochastic_surface.hlsli StochasticHostSurfaceClass): most pixels are simple
		// and take the one-closure surface. BR_STOCHASTIC_SURFACE_CLASSES=0 runs one dispatch with the any-class surface (A/B).
		const char* surfaceClasses = std::getenv("BR_STOCHASTIC_SURFACE_CLASSES");
		options.surfaceClasses = surfaceClasses && surfaceClasses[0] == '0' ? 0u : 6u;
		// Classes 5 and 6 are the pixels of 3 and 4 closures, and run only while such pixels can exist.
		options.activeSurfaceClasses = [] { return br::render::BrMaxStoredClosures() > 2u ? 6u : 4u; };
		// The simple class loads the stored guide targets, which hold a layered pixel's one-slab projection (with a term of its own
		// for a transmitting pixel's light from behind, stochastic_surface.hlsli). As the guide it is as
		// quiet as the full surface and unbiased, at a fifth to a ninth of the cost (docs/material/Materials_Budget_Study.md).
		options.simpleSurfaceGuides = true;

		options.declareSurface = DeclareSurface;
		options.declareLights = DeclareLights;
		// stochastic.visibility (shaders/host/stochastic/stochastic_visibility.hlsli): CLod's ray tracing scene and what the alpha test of
		// a ray's candidate hits reads (as the ray traced sun shadow declares).
		options.declareVisibility = [slabs](org::PassBuilder& builder) {
			org::clod::DeclareCLodRayTracing(builder);
			if (slabs) builder.ShaderResource(ResourceGroupResolver(slabs));
			builder.ConstantBuffer(kBrCLodFrameResource); // CLod::Frame (clodFetch reads it)
			builder.ShaderResource(Builtin::PerMeshBuffer, Builtin::CLod::AssemblyMaterialBases,
				Builtin::PerMaterialDataBuffer, kPerMaterialCoverageBuffer, Builtin::PerMeshInstanceBuffer, Builtin::InstanceDrawRecordBuffer, Builtin::PerInstanceTransformBuffer,
				Builtin::PerObjectBuffer, Builtin::CLod::MeshMetadata, Builtin::CLod::Groups,
				Builtin::CLod::AssemblyTransforms, Builtin::CLod::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemapIndices,
				Builtin::SkeletonResources::SkinningInstanceInfo, Builtin::Material::TextureStreamingMetadataBuffer);
		};
		// The hit test's variant (org::clod::CLodHostRayHitDefines: the material program table's coverage dispatch, OP6.3c). What it reads
		// is declared by org::clod::DeclareCLodRayTracing above.
		options.visibilityDefines = [] { return org::clod::CLodHostRayHitDefines(); };
		// The ray tracing scene's TLAS, CLAS info and instance rows (STOCHASTIC_HOST_ROOT0..2).
		options.visibilityRootValues = [rayTracing](std::span<uint32_t, org::stochasticdi::kHostRootValues> values) {
			if (!rayTracing) return;
			std::scoped_lock lock(rayTracing->FrameOperationMutex());
			values[0] = rayTracing->GetTlasSrv();
			values[1] = rayTracing->GetClasInfoSrv();
			values[2] = rayTracing->GetInstanceRowsSrv();
		};
		// A running average restarts when any light's row or the BVH changes. The light tables' revision and the resident texture
		// bytes are no use here: the revision also changes with shadow map assignments, which this lighting does not read, and
		// streaming churns, so the rows are hashed, and a texture that streams in sharper does not restart it.
		options.sceneRevision = [rayTracing](const org::IHostExecutionData* hostData) -> uint64_t {
			uint64_t hash = 14695981039346656037ull;
			const auto* update = hostData ? hostData->Get<UpdateContext>() : nullptr;
			if (update && update->lightTables) {
				for (const auto& image : update->lightTables->tableImages) {
					if (image) hash = Fnv(hash, image->data(), image->size());
				}
			}
			if (rayTracing) {
				const auto& stats = rayTracing->GetStats();
				const uint64_t bvh[3] = { stats.instances, stats.clustersInBvh, stats.clasBuildsTotal ^ (stats.clasFreedTotal << 32u) };
				hash = Fnv(hash, bvh, sizeof(bvh));
			}
			return hash;
		};
		return org::stochasticdi::MakeExtension(std::move(options));
	}

	std::shared_ptr<const org::stochasticdi::Frame> MakeBrStochasticFrame(const UpdateContext& update) {
		static const BrStochasticSettings settings;
		auto frame = std::make_shared<org::stochasticdi::Frame>();
		frame->width = update.renderResolution.x;
		frame->height = update.renderResolution.y;
		frame->frameNumber = update.frameNumber;
		if (update.hasPrimaryCamera) std::memcpy(&frame->camera, &update.primaryCamera.info, sizeof(frame->camera));
		frame->stagedRun = update.stagedRun;
		frame->historyLost = update.hasPrimaryCamera && update.primaryCamera.cut;
		frame->guiding = settings.guiding();
		frame->normalize = settings.normalize();
		frame->paired = settings.paired();
		frame->mixtureConfidence = settings.mixture();
		frame->visibilityGradient = settings.gradient();
		frame->samplesPerPixel = settings.samples();
		return frame;
	}

	org::ModuleBindings MakeBrStochasticBindings() {
		org::ModuleBindings bindings;
		const auto bind = [&](std::string_view logical, std::string_view host) {
			bindings.resources.emplace(std::string(logical), std::string(host));
		};
		bind(org::stochasticdi::in::LinearDepth, Builtin::PrimaryCamera::LinearDepthMap);
		bind(org::stochasticdi::in::Motion, Builtin::Surface::Motion);
		bind(org::stochasticdi::in::NormalRoughness, Builtin::Surface::NormalRoughness);
		bind(org::stochasticdi::in::DiffuseAlbedo, Builtin::Surface::BaseColorOpacity);
		bind(org::stochasticdi::in::SpecularAlbedo, Builtin::Surface::SpecularAo);
		bind(org::stochasticdi::in::Diffuse, Builtin::StochasticLighting::Diffuse);
		bind(org::stochasticdi::in::Specular, Builtin::StochasticLighting::Specular);
		return bindings;
	}

} // namespace br::render
