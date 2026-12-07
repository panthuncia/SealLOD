#include "Integrations/Stochastic/BrStochastic.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <mutex>
#include <utility>

#include <CLod/Runtime/CLodRayTracing.h>
#include <StochasticLighting/StochasticLighting.h>

#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BasicRenderer/Streaming/LightStateArtifacts.h"
#include "BuiltinResources.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Render/PassBuilders.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "Runtime/Settings/SettingsManager.h"

namespace br::render {

	namespace {

		static_assert(sizeof(CameraInfo) == sizeof(org::modules::scene::Camera));

		// Each frame's UpdateContext and the per-frame settings.
		class BrStochasticFrameSource final : public stochastic::IFrameSource {
		public:
			BrStochasticFrameSource() {
				auto& settings = SettingsManager::GetInstance();
				m_guiding = settings.getSettingGetter<bool>("stochasticLightingGuiding");
				m_normalize = settings.getSettingGetter<bool>("stochasticLightingNormalize");
				m_paired = settings.getSettingGetter<bool>("stochasticLightingPaired");
				m_mixture = settings.getSettingGetter<bool>("stochasticLightingMixtureConfidence");
				m_gradient = settings.getSettingGetter<bool>("stochasticLightingVisibilityGradient");
				m_samples = settings.getSettingGetter<uint32_t>("stochasticLightingSamplesPerPixel");
			}

			std::shared_ptr<const stochastic::Frame> ReadFrame(const org::IHostExecutionData* hostData) const override {
				const auto* update = hostData ? hostData->Get<UpdateContext>() : nullptr;
				if (!update) return nullptr;
				auto frame = std::make_shared<stochastic::Frame>();
				frame->width = update->renderResolution.x;
				frame->height = update->renderResolution.y;
				frame->frameNumber = update->frameNumber;
				if (update->hasPrimaryCamera) std::memcpy(&frame->camera, &update->primaryCamera.info, sizeof(frame->camera));
				frame->stagedRun = update->stagedRun;
				frame->guiding = m_guiding();
				frame->normalize = m_normalize();
				frame->paired = m_paired();
				frame->mixtureConfidence = m_mixture();
				frame->visibilityGradient = m_gradient();
				frame->samplesPerPixel = m_samples();
				return frame;
			}

		private:
			std::function<bool()> m_guiding, m_normalize, m_paired, m_mixture, m_gradient;
			std::function<uint32_t()> m_samples;
		};

		uint64_t Fnv(uint64_t hash, const void* data, size_t size) {
			const auto* bytes = static_cast<const unsigned char*>(data);
			for (size_t index = 0; index < size; ++index) hash = (hash ^ bytes[index]) * 1099511628211ull;
			return hash;
		}

		// stochastic.lights.v1 (shaders/host/stochastic_lights.hlsli): the light table, the per-frame lighting constants, the
		// camera (the light grid's slices) and the light grid.
		void DeclareLights(org::PassBuilder& builder) {
			builder.ConstantBuffer(Builtin::PerFrameBuffer);
			builder.ShaderResource(Builtin::CameraBuffer, Builtin::Light::InfoBuffer, Builtin::Light::ActiveLightIndices,
				Builtin::Light::GridCells, Builtin::Light::GridIndices);
		}

		// stochastic.surface.v1 (shaders/host/stochastic_surface.hlsli): the canonical surface and its OpenPBR shading, as the
		// deferred pass declares them.
		void DeclareSurface(org::PassBuilder& builder) {
			builder.ShaderResource(Builtin::PerMeshBuffer, Builtin::PerMaterialDataBuffer, Builtin::PerMaterialOpenPBRDataBuffer,
				Builtin::Surface::BaseColorOpacity, Builtin::Surface::NormalRoughness, Builtin::Surface::SpecularAo, Builtin::Surface::Emissive,
				Builtin::Surface::Identity, Builtin::Surface::Payload0, Builtin::Surface::Payload1, Builtin::Surface::Records,
				Builtin::OpenPBR::FuzzLTC, Builtin::OpenPBR::IdealMetalEnergyComplement, Builtin::OpenPBR::IdealMetalAverageEnergyComplement,
				Builtin::OpenPBR::OpaqueDielectricAverageEnergyComplement);
			builder.ShaderResource(Builtin::OpenPBR::OpaqueDielectricEnergyComplement,
				org::SrvView{ static_cast<uint32_t>(org::SRVViewType::Texture2DArrayFull) });
		}

	} // namespace

	std::unique_ptr<org::IRenderGraphExtension> MakeBrStochasticExtension(std::shared_ptr<clod::ICLodRayTracingScene> rayTracing,
		std::shared_ptr<org::ResourceGroup> slabs) {
		auto& settings = SettingsManager::GetInstance();
		static const auto frameSource = std::make_shared<const BrStochasticFrameSource>();

		stochastic::Options options;
		if (auto* host = CLodModuleHost()) options.host = host;
		else options.host = &BrDefaultModuleHost();
		options.frameSource = frameSource;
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

		options.declareSurface = DeclareSurface;
		options.declareLights = DeclareLights;
		// stochastic.visibility.v1 (shaders/host/stochastic_visibility.hlsli): CLod's ray tracing scene and what the alpha test of
		// a ray's candidate hits reads (as the ray traced sun shadow declares).
		options.declareVisibility = [slabs](org::PassBuilder& builder) {
			clod::DeclareCLodRayTracing(builder);
			if (slabs) builder.ShaderResource(ResourceGroupResolver(slabs));
			builder.ConstantBuffer(kBrCLodFrameResource); // CLod::Frame (clodFetch reads it)
			builder.ShaderResource(Builtin::PerMeshBuffer, Builtin::CLod::AssemblyMaterialBases,
				Builtin::PerMaterialDataBuffer, Builtin::PerMeshInstanceBuffer, Builtin::InstanceDrawRecordBuffer, Builtin::PerInstanceTransformBuffer,
				Builtin::PerObjectBuffer, Builtin::CLod::MeshMetadata, Builtin::CLod::Groups,
				Builtin::CLod::AssemblyTransforms, Builtin::CLod::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemapIndices,
				Builtin::SkeletonResources::SkinningInstanceInfo, Builtin::Material::TextureStreamingMetadataBuffer);
		};
		// The ray tracing scene's TLAS, CLAS info and instance rows (STOCHASTIC_HOST_ROOT0..2).
		options.visibilityRootValues = [rayTracing](std::span<uint32_t, stochastic::kHostRootValues> values) {
			if (!rayTracing) return;
			std::scoped_lock lock(rayTracing->FrameOperationMutex());
			values[0] = rayTracing->GetTlasSrv();
			values[1] = rayTracing->GetClasInfoSrv();
			values[2] = rayTracing->GetInstanceRowsSrv();
		};
		// A running average restarts when any light's row or the BVH changes. The light tables' revision and the resident texture
		// bytes are no use here: both change every frame with nothing visible changing (lights are re-uploaded each frame, and
		// streaming churns), so the rows are hashed, and a texture that streams in sharper does not restart it.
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
		return stochastic::MakeExtension(std::move(options));
	}

	org::ModuleBindings MakeBrStochasticBindings() {
		org::ModuleBindings bindings;
		const auto bind = [&](std::string_view logical, std::string_view host) {
			bindings.resources.emplace(std::string(logical), std::string(host));
		};
		bind(stochastic::in::LinearDepth, Builtin::PrimaryCamera::LinearDepthMap);
		bind(stochastic::in::Motion, Builtin::Surface::Motion);
		bind(stochastic::in::NormalRoughness, Builtin::Surface::NormalRoughness);
		bind(stochastic::in::DiffuseAlbedo, Builtin::Surface::BaseColorOpacity);
		bind(stochastic::in::SpecularAlbedo, Builtin::Surface::SpecularAo);
		bind(stochastic::in::Diffuse, Builtin::StochasticLighting::Diffuse);
		bind(stochastic::in::Specular, Builtin::StochasticLighting::Specular);
		return bindings;
	}

} // namespace br::render
