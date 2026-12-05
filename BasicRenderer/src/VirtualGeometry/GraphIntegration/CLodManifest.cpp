#include "VirtualGeometry/GraphIntegration/CLodManifest.h"

#include <iterator>
#include <string>
#include <string_view>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodAnchors.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"

namespace clod {

	namespace {
		// The logical name of a CLodIn constant is its qualified name. Naming the constant makes a misspelt row fail to compile.
		constexpr std::string_view LogicalName(std::string_view /*constant*/, std::string_view logical) { return logical; }
#define CLOD_IMPORT(name) LogicalName(name, #name)

		// Every host resource CLod imports (the CLodIn namespace), in header order.
		constexpr std::string_view kCLodImports[] = {
			CLOD_IMPORT(CLodIn::CameraBuffer),
			CLOD_IMPORT(CLodIn::CullingCameraBuffer),
			CLOD_IMPORT(CLodIn::DebugVisualization),
			CLOD_IMPORT(CLodIn::InstanceDrawRecordBuffer),
			CLOD_IMPORT(CLodIn::NormalMatrixBuffer),
			CLOD_IMPORT(CLodIn::PerFrameBuffer),
			CLOD_IMPORT(CLodIn::PerInstanceTransformBuffer),
			CLOD_IMPORT(CLodIn::PerMaterialDataBuffer),
			CLOD_IMPORT(CLodIn::PerMaterialEvalDataBuffer),
			CLOD_IMPORT(CLodIn::PerMaterialOpenPBRDataBuffer),
			CLOD_IMPORT(CLodIn::PerMeshBuffer),
			CLOD_IMPORT(CLodIn::PerMeshInstanceBuffer),
			CLOD_IMPORT(CLodIn::PerObjectBuffer),
			CLOD_IMPORT(CLodIn::SkinnedAssemblyPlacements),
			CLOD_IMPORT(CLodIn::Color::HDRColorTarget),
			CLOD_IMPORT(CLodIn::DynamicWind::VisibleSkeletonMembership),
			CLOD_IMPORT(CLodIn::Environment::InfoBuffer),
			CLOD_IMPORT(CLodIn::Environment::PrefilteredCubemapsGroup),
			CLOD_IMPORT(CLodIn::IndirectCommandBuffers::Master),
			CLOD_IMPORT(CLodIn::Light::ActiveLightIndices),
			CLOD_IMPORT(CLodIn::Light::BufferGroup),
			CLOD_IMPORT(CLodIn::Light::DirectionalLightCascadeBuffer),
			CLOD_IMPORT(CLodIn::Light::GridCells),
			CLOD_IMPORT(CLodIn::Light::GridIndices),
			CLOD_IMPORT(CLodIn::Light::InfoBuffer),
			CLOD_IMPORT(CLodIn::Material::TextureStreamingFeedbackBuffer),
			CLOD_IMPORT(CLodIn::Material::TextureStreamingMetadataBuffer),
			CLOD_IMPORT(CLodIn::Noise::BlueNoise2D),
			CLOD_IMPORT(CLodIn::OpenPBR::FuzzLTC),
			CLOD_IMPORT(CLodIn::OpenPBR::IdealMetalAverageEnergyComplement),
			CLOD_IMPORT(CLodIn::OpenPBR::IdealMetalEnergyComplement),
			CLOD_IMPORT(CLodIn::OpenPBR::OpaqueDielectricAverageEnergyComplement),
			CLOD_IMPORT(CLodIn::OpenPBR::OpaqueDielectricEnergyComplement),
			CLOD_IMPORT(CLodIn::PrimaryCamera::DepthTexture),
			CLOD_IMPORT(CLodIn::PrimaryCamera::LinearDepthMap),
			CLOD_IMPORT(CLodIn::PrimaryCamera::ProjectedDepthTexture),
			CLOD_IMPORT(CLodIn::PrimaryCamera::VisibilityTexture),
			CLOD_IMPORT(CLodIn::RayTracing::SunShadow),
			CLOD_IMPORT(CLodIn::SkeletonResources::BoneTransforms),
			CLOD_IMPORT(CLodIn::SkeletonResources::InverseBindMatrices),
			CLOD_IMPORT(CLodIn::SkeletonResources::InverseSkinMatrices),
			CLOD_IMPORT(CLodIn::SkeletonResources::SkinningInstanceInfo),
			CLOD_IMPORT(CLodIn::Surface::BaseColorOpacity),
			CLOD_IMPORT(CLodIn::Surface::DeviceDepth),
			CLOD_IMPORT(CLodIn::Surface::Emissive),
			CLOD_IMPORT(CLodIn::Surface::Identity),
			CLOD_IMPORT(CLodIn::Surface::Motion),
			CLOD_IMPORT(CLodIn::Surface::NormalRoughness),
			CLOD_IMPORT(CLodIn::Surface::Payload0),
			CLOD_IMPORT(CLodIn::Surface::Payload1),
			CLOD_IMPORT(CLodIn::Surface::SpecularAo),
			CLOD_IMPORT(CLodIn::Terrain::LayerRefs),
			CLOD_IMPORT(CLodIn::Terrain::Layers),
			CLOD_IMPORT(CLodIn::Terrain::Regions),
			CLOD_IMPORT(CLodIn::Terrain::RvtAlbedoAtlas),
			CLOD_IMPORT(CLodIn::Terrain::RvtClipInfos),
			CLOD_IMPORT(CLodIn::Terrain::RvtCounters),
			CLOD_IMPORT(CLodIn::Terrain::RvtHeightAtlas),
			CLOD_IMPORT(CLodIn::Terrain::RvtHeightResidentCache),
			CLOD_IMPORT(CLodIn::Terrain::RvtInfo),
			CLOD_IMPORT(CLodIn::Terrain::RvtMaterialAtlas),
			CLOD_IMPORT(CLodIn::Terrain::RvtNormalAtlas),
			CLOD_IMPORT(CLodIn::Terrain::RvtPageKeys),
			CLOD_IMPORT(CLodIn::Terrain::RvtPageTable),
			CLOD_IMPORT(CLodIn::Terrain::RvtPhysicalPageAtlas),
			CLOD_IMPORT(CLodIn::Terrain::RvtPhysicalPageOwner),
			CLOD_IMPORT(CLodIn::Terrain::RvtRequestList),
			CLOD_IMPORT(CLodIn::Terrain::RvtRequestMasks),
			CLOD_IMPORT(CLodIn::Terrain::RvtStats),
			CLOD_IMPORT(CLodIn::Terrain::Sets),
			CLOD_IMPORT(CLodIn::Terrain::StochasticLayers),
			CLOD_IMPORT(CLodIn::Terrain::WeightBlocks),
		};

#undef CLOD_IMPORT

		const char* ModuleName(CLodManifestRole role)
		{
			switch (role) {
			case CLodManifestRole::Core: return "CLod";
			case CLodManifestRole::Alpha: return "CLodAlpha";
			case CLodManifestRole::Shadow: return "CLodShadow";
			case CLodManifestRole::RayTracing: return "CLodRayTracing";
			case CLodManifestRole::StreamingTail: return "CLodStreamingTail";
			}
			return "CLod";
		}
	} // namespace

	org::ModuleManifest MakeCLodManifest(CLodManifestRole role)
	{
		org::ModuleManifest manifest;
		manifest.module = ModuleName(role);
		if (role == CLodManifestRole::StreamingTail) return manifest;

		manifest.imports.reserve(std::size(kCLodImports) + 1u);
		if (role == CLodManifestRole::Core) {
			// A host's own visibility target for CLod to write. Nothing binds it yet: the renderer makes the visibility buffer
			// and the views carry it (CLodViewInput::visibility).
			manifest.imports.push_back({ .logical = "CLodIn::VisibilityBuffer", .required = false, .kind = org::ResourceKind::Texture });
		}
		for (const std::string_view logical : kCLodImports) {
			manifest.imports.push_back({ .logical = std::string(logical), .required = false });
		}
		if (role == CLodManifestRole::Core) {
			for (const auto anchor : kAnchors) manifest.anchorsExported.emplace_back(anchor);
		}
		return manifest;
	}

} // namespace clod
