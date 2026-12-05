#include "VirtualGeometry/GraphIntegration/CLodManifest.h"

#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodAnchors.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"

namespace clod {

	namespace {
		struct CLodImport {
			std::string_view logical;
			bool required;
		};

		// The logical name of a CLodIn constant is its qualified name. Naming the constant makes a misspelt row fail to compile.
		constexpr std::string_view LogicalName(std::string_view /*constant*/, std::string_view logical) { return logical; }
#define CLOD_REQUIRED(name) CLodImport{ LogicalName(name, #name), true }
#define CLOD_OPTIONAL(name) CLodImport{ LogicalName(name, #name), false }

		// Each role lists the CLodIn constants the passes it builds declare. A role whose passes depend on options lists the union
		// over them. Required: a Scene or View import the role's passes use whenever it builds any (its culling, or for the
		// geometry roles also its fixed-function raster), which the host must register; everything else is optional.
		//
		// The pass sets, from CLodRasterPipeline::GatherStructuralPasses and the variants' ICLodPipelineVariant hooks:
		// - Core (CLodExtension, two-pass visibility): culling (compute or work graph), Reyes, raster bucket compaction, the
		//   hardware, software and voxel cluster raster, Reyes patch raster (CLodVisibilityVariant), the per-view linear depth
		//   copy, and with unified culling the ray tracing scene build and ray traced visibility (CLodRayTracingVariant hands
		//   them to core's pass list, so they run under core's manifest).
		// - Alpha (CLodAlphaVariant, single-pass deep visibility): culling, Reyes, raster bucket compaction, the hardware cluster
		//   raster in its occupancy, AVBOIT and shading modes, Reyes deep visibility raster, and the deep visibility resolve.
		// - Shadow (CLodShadowVariant, two-pass into the virtual shadow map): culling, Reyes (Reyes raster mode), raster bucket
		//   compaction, the hardware, software and voxel cluster raster, Reyes shadow raster, and the page management passes.
		// - RayTracing (CLodRayTracingVariant with its own view, cull-only): culling and the ray tracing passes. Over core's
		//   culling it builds no passes, so its manifest is never checked.

		constexpr CLodImport kCoreImports[] = {
			CLOD_REQUIRED(CLodIn::Scene::DrawRecords),
			CLOD_REQUIRED(CLodIn::Scene::MeshTemplates),
			CLOD_REQUIRED(CLodIn::Scene::MeshRecords),
			CLOD_REQUIRED(CLodIn::Scene::InstanceTransforms),
			CLOD_REQUIRED(CLodIn::Scene::ObjectTransforms),
			CLOD_REQUIRED(CLodIn::Scene::NormalMatrices),
			CLOD_REQUIRED(CLodIn::Scene::SkinnedAssemblyPlacements),
			CLOD_REQUIRED(CLodIn::View::Cameras),
			CLOD_REQUIRED(CLodIn::View::CullingCameras),
			CLOD_REQUIRED(CLodIn::View::FrameConstants),
			CLOD_OPTIONAL(CLodIn::View::PrimaryVisibility), // ray traced primary visibility, with unified culling
			CLOD_OPTIONAL(CLodIn::Deformation::BoneTransforms),
			CLOD_OPTIONAL(CLodIn::Deformation::InverseSkinMatrices),
			CLOD_OPTIONAL(CLodIn::Deformation::SkinningInstanceInfo),
			CLOD_OPTIONAL(CLodIn::Deformation::WindSkeletonMembership),
			CLOD_OPTIONAL(CLodIn::Outputs::ProjectedDepth),
			CLOD_OPTIONAL(CLodIn::Outputs::DeviceDepth),
			CLOD_OPTIONAL(CLodIn::Outputs::DebugVisualization),
			// Interface-owned (material).
			CLOD_OPTIONAL(CLodIn::Material::MaterialData),
			CLOD_OPTIONAL(CLodIn::Material::EvalData),
			CLOD_OPTIONAL(CLodIn::Material::OpenPBRData),
			CLOD_OPTIONAL(CLodIn::Material::TextureStreamingFeedback),
			CLOD_OPTIONAL(CLodIn::Material::TextureStreamingMetadata),
		};

		constexpr CLodImport kAlphaImports[] = {
			CLOD_REQUIRED(CLodIn::Scene::DrawRecords),
			CLOD_REQUIRED(CLodIn::Scene::MeshTemplates),
			CLOD_REQUIRED(CLodIn::Scene::MeshRecords),
			CLOD_REQUIRED(CLodIn::Scene::InstanceTransforms),
			CLOD_REQUIRED(CLodIn::Scene::ObjectTransforms),
			CLOD_REQUIRED(CLodIn::Scene::NormalMatrices),
			CLOD_REQUIRED(CLodIn::Scene::SkinnedAssemblyPlacements),
			CLOD_REQUIRED(CLodIn::View::Cameras),
			CLOD_REQUIRED(CLodIn::View::CullingCameras),
			CLOD_REQUIRED(CLodIn::View::FrameConstants),
			CLOD_OPTIONAL(CLodIn::Deformation::BoneTransforms),
			CLOD_OPTIONAL(CLodIn::Deformation::InverseSkinMatrices),
			CLOD_OPTIONAL(CLodIn::Deformation::SkinningInstanceInfo),
			CLOD_OPTIONAL(CLodIn::Deformation::WindSkeletonMembership),
			CLOD_OPTIONAL(CLodIn::Outputs::HDRColor),
			CLOD_OPTIONAL(CLodIn::Outputs::DebugVisualization),
			// Interface-owned (material).
			CLOD_OPTIONAL(CLodIn::Material::MaterialData),
			CLOD_OPTIONAL(CLodIn::Material::EvalData),
			CLOD_OPTIONAL(CLodIn::Material::OpenPBRData),
			CLOD_OPTIONAL(CLodIn::Material::TextureStreamingFeedback),
			CLOD_OPTIONAL(CLodIn::Material::TextureStreamingMetadata),
			// Interface-owned (transparent shading): the AVBOIT shading raster and the deep visibility resolve.
			CLOD_OPTIONAL(CLodIn::TransparentShading::Light::ActiveLightIndices),
			CLOD_OPTIONAL(CLodIn::TransparentShading::Light::BufferGroup),
			CLOD_OPTIONAL(CLodIn::TransparentShading::Light::DirectionalLightCascadeBuffer),
			CLOD_OPTIONAL(CLodIn::TransparentShading::Light::GridCells),
			CLOD_OPTIONAL(CLodIn::TransparentShading::Light::GridIndices),
			CLOD_OPTIONAL(CLodIn::TransparentShading::Light::InfoBuffer),
			CLOD_OPTIONAL(CLodIn::TransparentShading::Environment::InfoBuffer),
			CLOD_OPTIONAL(CLodIn::TransparentShading::Environment::PrefilteredCubemapsGroup),
			CLOD_OPTIONAL(CLodIn::TransparentShading::OpenPBR::FuzzLTC),
			CLOD_OPTIONAL(CLodIn::TransparentShading::OpenPBR::IdealMetalAverageEnergyComplement),
			CLOD_OPTIONAL(CLodIn::TransparentShading::OpenPBR::IdealMetalEnergyComplement),
			CLOD_OPTIONAL(CLodIn::TransparentShading::OpenPBR::OpaqueDielectricAverageEnergyComplement),
			CLOD_OPTIONAL(CLodIn::TransparentShading::OpenPBR::OpaqueDielectricEnergyComplement),
			CLOD_OPTIONAL(CLodIn::TransparentShading::Noise::BlueNoise2D),
		};

		constexpr CLodImport kShadowImports[] = {
			CLOD_REQUIRED(CLodIn::Scene::DrawRecords),
			CLOD_REQUIRED(CLodIn::Scene::MeshTemplates),
			CLOD_REQUIRED(CLodIn::Scene::MeshRecords),
			CLOD_REQUIRED(CLodIn::Scene::InstanceTransforms),
			CLOD_REQUIRED(CLodIn::Scene::ObjectTransforms),
			CLOD_REQUIRED(CLodIn::Scene::NormalMatrices),
			CLOD_REQUIRED(CLodIn::Scene::SkinnedAssemblyPlacements),
			CLOD_REQUIRED(CLodIn::View::Cameras),
			CLOD_REQUIRED(CLodIn::View::CullingCameras),
			CLOD_REQUIRED(CLodIn::View::FrameConstants),
			CLOD_REQUIRED(CLodIn::View::PrimaryLinearDepth), // page marking (VirtualShadowMapBuildMarkTilesPass)
			CLOD_OPTIONAL(CLodIn::Deformation::BoneTransforms),
			CLOD_OPTIONAL(CLodIn::Deformation::InverseSkinMatrices),
			CLOD_OPTIONAL(CLodIn::Deformation::SkinningInstanceInfo),
			CLOD_OPTIONAL(CLodIn::Deformation::WindSkeletonMembership),
			CLOD_OPTIONAL(CLodIn::Outputs::DebugVisualization),
			// Interface-owned (material).
			CLOD_OPTIONAL(CLodIn::Material::MaterialData),
			CLOD_OPTIONAL(CLodIn::Material::OpenPBRData),
			CLOD_OPTIONAL(CLodIn::Material::TextureStreamingFeedback),
			CLOD_OPTIONAL(CLodIn::Material::TextureStreamingMetadata),
		};

		constexpr CLodImport kRayTracingImports[] = {
			CLOD_REQUIRED(CLodIn::Scene::DrawRecords),
			CLOD_REQUIRED(CLodIn::Scene::MeshTemplates),
			CLOD_REQUIRED(CLodIn::Scene::MeshRecords),
			CLOD_REQUIRED(CLodIn::Scene::InstanceTransforms),
			CLOD_REQUIRED(CLodIn::Scene::ObjectTransforms),
			CLOD_REQUIRED(CLodIn::Scene::SkinnedAssemblyPlacements),
			CLOD_REQUIRED(CLodIn::View::Cameras),
			CLOD_REQUIRED(CLodIn::View::CullingCameras),
			CLOD_REQUIRED(CLodIn::View::FrameConstants),
			CLOD_OPTIONAL(CLodIn::View::PrimaryVisibility), // ray traced primary visibility, when it is on
			CLOD_OPTIONAL(CLodIn::Deformation::BoneTransforms),
			CLOD_OPTIONAL(CLodIn::Deformation::InverseSkinMatrices),
			CLOD_OPTIONAL(CLodIn::Deformation::SkinningInstanceInfo),
			CLOD_OPTIONAL(CLodIn::Deformation::WindSkeletonMembership),
			CLOD_OPTIONAL(CLodIn::Outputs::DebugVisualization),
			// Interface-owned (material).
			CLOD_OPTIONAL(CLodIn::Material::MaterialData),
			CLOD_OPTIONAL(CLodIn::Material::TextureStreamingFeedback),
			CLOD_OPTIONAL(CLodIn::Material::TextureStreamingMetadata),
		};

		// Interface-owned (material): the terrain material and its virtual texture, which Reyes displacement samples. Core
		// (Reyes patch raster, work graph Reyes culling), Alpha (Reyes deep visibility raster) and Shadow (Reyes shadow raster)
		// use them; the ray tracing view's culling does not run Reyes.
		constexpr CLodImport kTerrainImports[] = {
			CLOD_OPTIONAL(CLodIn::Material::Terrain::LayerRefs),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::Layers),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::Regions),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtAlbedoAtlas),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtClipInfos),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtCounters),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtHeightAtlas),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtHeightResidentCache),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtInfo),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtMaterialAtlas),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtNormalAtlas),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtPageKeys),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtPageTable),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtPhysicalPageAtlas),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtPhysicalPageOwner),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtRequestList),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtRequestMasks),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::RvtStats),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::Sets),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::StochasticLayers),
			CLOD_OPTIONAL(CLodIn::Material::Terrain::WeightBlocks),
		};

#undef CLOD_OPTIONAL
#undef CLOD_REQUIRED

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

		void AddImports(org::ModuleManifest& manifest, std::initializer_list<std::span<const CLodImport>> lists)
		{
			for (const auto list : lists) {
				for (const CLodImport& import : list) {
					manifest.imports.push_back({ .logical = std::string(import.logical), .required = import.required });
				}
			}
		}
	} // namespace

	org::ModuleManifest MakeCLodManifest(CLodManifestRole role)
	{
		org::ModuleManifest manifest;
		manifest.module = ModuleName(role);
		switch (role) {
		case CLodManifestRole::Core:
			AddImports(manifest, { kCoreImports, kTerrainImports });
			for (const auto anchor : kAnchors) manifest.anchorsExported.emplace_back(anchor);
			break;
		case CLodManifestRole::Alpha: AddImports(manifest, { kAlphaImports, kTerrainImports }); break;
		case CLodManifestRole::Shadow: AddImports(manifest, { kShadowImports, kTerrainImports }); break;
		case CLodManifestRole::RayTracing: AddImports(manifest, { kRayTracingImports }); break;
		case CLodManifestRole::StreamingTail: break;
		}
		return manifest;
	}

} // namespace clod
