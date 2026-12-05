#include "VirtualGeometry/Integration/BrCLodBindings.h"

#include <initializer_list>
#include <string>
#include <utility>

#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include "BuiltinResources.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodShaderInterfaces.h"

namespace br::render {

	namespace {
		// Every CLod resource name with the renderer's graph name for it: X(constant, host name). The constant's qualified name is
		// its logical name. Two names have no generated Builtin entry and were always literals in the renderer: they are
		// spelled out here.
#define BR_CLOD_RESOURCE_NAMES(X) \
	X(CLod::Offsets, Builtin::CLod::Offsets) \
	X(CLod::Groups, Builtin::CLod::Groups) \
	X(CLod::GroupChunks, Builtin::CLod::GroupChunks) \
	X(CLod::GroupPageMap, Builtin::CLod::GroupPageMap) \
	X(CLod::Segments, Builtin::CLod::Segments) \
	X(CLod::MeshMetadata, Builtin::CLod::MeshMetadata) \
	X(CLod::Nodes, Builtin::CLod::Nodes) \
	X(CLod::NodeSkinningInfos, Builtin::CLod::NodeSkinningInfos) \
	X(CLod::NodeBoneIndices, Builtin::CLod::NodeBoneIndices) \
	X(CLod::AssemblyTransforms, Builtin::CLod::AssemblyTransforms) \
	X(CLod::AssemblyInstances, Builtin::CLod::AssemblyInstances) \
	X(CLod::AssemblyMaterialBases, Builtin::CLod::AssemblyMaterialBases) \
	X(CLod::MaterialPalettes, Builtin::CLod::MaterialPalettes) \
	X(CLod::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemaps) \
	X(CLod::AssemblyBoneRemapIndices, Builtin::CLod::AssemblyBoneRemapIndices) \
	X(CLod::PageTable, Builtin::CLod::PageTable) \
	X(CLod::LevelInfos, std::string_view{ "Builtin::CLod::LevelInfos" }) \
	X(CLod::StreamingLoadCounter, Builtin::CLod::StreamingLoadCounter) \
	X(CLod::StreamingLoadRequestKeys, Builtin::CLod::StreamingLoadRequestKeys) \
	X(CLod::StreamingLoadRequests, Builtin::CLod::StreamingLoadRequests) \
	X(CLod::StreamingTouchedGroups, Builtin::CLod::StreamingTouchedGroups) \
	X(CLod::StreamingTouchedGroupsBits, Builtin::CLod::StreamingTouchedGroupsBits) \
	X(CLod::StreamingTouchedGroupsCounter, Builtin::CLod::StreamingTouchedGroupsCounter) \
	X(CLod::StreamingNonResidentBits, Builtin::CLod::StreamingNonResidentBits) \
	X(CLod::StreamingRuntimeState, Builtin::CLod::StreamingRuntimeState) \
	X(CLodVsm::ClipmapInfo, Builtin::Shadows::CLodClipmapInfo) \
	X(CLodVsm::PhysicalPages, Builtin::Shadows::CLodPhysicalPages) \
	X(CLodVsm::PageTable, Builtin::Shadows::CLodPageTable) \
	X(CLodVsm::PageMetadata, Builtin::Shadows::CLodPageMetadata) \
	X(CLodVsm::Stats, Builtin::Shadows::CLodStats) \
	X(CLodVsm::DirectionalPageViewInfo, Builtin::Shadows::CLodDirectionalPageViewInfo) \
	X(CLodVsm::CompactMainCamera, Builtin::Shadows::CLodCompactMainCamera) \
	X(CLodVsm::CompactShadowCameras, Builtin::Shadows::CLodCompactShadowCameras) \
	X(CLodRt::BlasCache, Builtin::RayTracing::BlasCache) \
	X(CLodRt::BlasData, Builtin::RayTracing::BlasData) \
	X(CLodRt::ClasInfo, Builtin::RayTracing::ClasInfo) \
	X(CLodRt::ClasPool, Builtin::RayTracing::ClasPool) \
	X(CLodRt::InstanceRows, Builtin::RayTracing::InstanceRows) \
	X(CLodRt::MicromapArrays, Builtin::RayTracing::MicromapArrays) \
	X(CLodRt::Tlas, Builtin::RayTracing::Tlas) \
	X(CLodIn::Scene::DrawRecords, Builtin::InstanceDrawRecordBuffer) \
	X(CLodIn::Scene::MeshTemplates, Builtin::PerMeshInstanceBuffer) \
	X(CLodIn::Scene::MeshRecords, Builtin::PerMeshBuffer) \
	X(CLodIn::Scene::InstanceTransforms, Builtin::PerInstanceTransformBuffer) \
	X(CLodIn::Scene::ObjectTransforms, Builtin::PerObjectBuffer) \
	X(CLodIn::Scene::NormalMatrices, Builtin::NormalMatrixBuffer) \
	X(CLodIn::Scene::SkinnedAssemblyPlacements, Builtin::SkinnedAssemblyPlacements) \
	X(CLodIn::View::Cameras, Builtin::CameraBuffer) \
	X(CLodIn::View::CullingCameras, Builtin::CullingCameraBuffer) \
	X(CLodIn::View::FrameConstants, Builtin::PerFrameBuffer) \
	X(CLodIn::View::PrimaryVisibility, Builtin::PrimaryCamera::VisibilityTexture) \
	X(CLodIn::View::PrimaryLinearDepth, Builtin::PrimaryCamera::LinearDepthMap) \
	X(CLodIn::Deformation::BoneTransforms, Builtin::SkeletonResources::BoneTransforms) \
	X(CLodIn::Deformation::InverseSkinMatrices, Builtin::SkeletonResources::InverseSkinMatrices) \
	X(CLodIn::Deformation::SkinningInstanceInfo, Builtin::SkeletonResources::SkinningInstanceInfo) \
	X(CLodIn::Deformation::WindSkeletonMembership, std::string_view{ "Builtin::DynamicWind::VisibleSkeletonMembership" }) \
	X(CLodIn::TransparentShading::Light::ActiveLightIndices, Builtin::Light::ActiveLightIndices) \
	X(CLodIn::TransparentShading::Light::BufferGroup, Builtin::Light::BufferGroup) \
	X(CLodIn::TransparentShading::Light::DirectionalLightCascadeBuffer, Builtin::Light::DirectionalLightCascadeBuffer) \
	X(CLodIn::TransparentShading::Light::GridCells, Builtin::Light::GridCells) \
	X(CLodIn::TransparentShading::Light::GridIndices, Builtin::Light::GridIndices) \
	X(CLodIn::TransparentShading::Light::InfoBuffer, Builtin::Light::InfoBuffer) \
	X(CLodIn::TransparentShading::Environment::InfoBuffer, Builtin::Environment::InfoBuffer) \
	X(CLodIn::TransparentShading::Environment::PrefilteredCubemapsGroup, Builtin::Environment::PrefilteredCubemapsGroup) \
	X(CLodIn::TransparentShading::OpenPBR::FuzzLTC, Builtin::OpenPBR::FuzzLTC) \
	X(CLodIn::TransparentShading::OpenPBR::IdealMetalAverageEnergyComplement, Builtin::OpenPBR::IdealMetalAverageEnergyComplement) \
	X(CLodIn::TransparentShading::OpenPBR::IdealMetalEnergyComplement, Builtin::OpenPBR::IdealMetalEnergyComplement) \
	X(CLodIn::TransparentShading::OpenPBR::OpaqueDielectricAverageEnergyComplement, Builtin::OpenPBR::OpaqueDielectricAverageEnergyComplement) \
	X(CLodIn::TransparentShading::OpenPBR::OpaqueDielectricEnergyComplement, Builtin::OpenPBR::OpaqueDielectricEnergyComplement) \
	X(CLodIn::TransparentShading::Noise::BlueNoise2D, Builtin::Noise::BlueNoise2D) \
	X(CLodIn::Outputs::HDRColor, Builtin::Color::HDRColorTarget) \
	X(CLodIn::Outputs::ProjectedDepth, Builtin::PrimaryCamera::ProjectedDepthTexture) \
	X(CLodIn::Outputs::DeviceDepth, Builtin::Surface::DeviceDepth) \
	X(CLodIn::Outputs::DebugVisualization, Builtin::DebugVisualization)

		// Exactness guard for stage 3a: every constant still holds the renderer's exact name, so no resource string changes.
		// Stage 3b drops these asserts when it flips the constants to their logical names.
#define BR_CLOD_CHECK_HOST_NAME(constant, host) static_assert((constant) == (host), #constant " is not the renderer's name for it");
		BR_CLOD_RESOURCE_NAMES(BR_CLOD_CHECK_HOST_NAME)
#undef BR_CLOD_CHECK_HOST_NAME

		using org::modules::ShaderInterface;
		using org::modules::ShaderInterfaceAccess;
		using org::modules::ShaderInterfaceResource;

		// Not in the generated Builtin table; the renderer's materials register it under this literal.
		constexpr std::string_view kPerMaterialEvalDataBuffer = "Builtin::PerMaterialEvalDataBuffer";

		ShaderInterfaceResource Srv(std::string_view name) { return { .name = std::string(name), .access = ShaderInterfaceAccess::ShaderResource }; }
		ShaderInterfaceResource Uav(std::string_view name) { return { .name = std::string(name), .access = ShaderInterfaceAccess::UnorderedAccess }; }

		ShaderInterface MakeInterface(std::string_view id, std::string_view include, std::initializer_list<ShaderInterfaceResource> resources)
		{
			ShaderInterface shaderInterface;
			shaderInterface.id = std::string(id);
			shaderInterface.include = std::string(include);
			shaderInterface.resources.assign(resources.begin(), resources.end());
			return shaderInterface;
		}
	} // namespace

	// Each list is what CLod's passes declared by name before the interfaces existed, with the same access (whole resources, the
	// default view), so the passes' declarations are unchanged. Two interfaces a pass uses may list the same resource; the pass
	// declares it once. Which pass uses which (CLodShaderInterfaces.h has the HLSL each covers):
	// - clod.material.v1: ray tracing CLAS build, Reyes raster work build.
	// - clod.material.raster.v1: compute culling, work graph culling, hardware and software raster, raster bucket histogram and
	//   compaction, Reyes classification; ray traced visibility declares only its reads.
	// - clod.material.ray.v1: ray tracing TLAS build (with clod.material.v1 and clod.material.raster.v1).
	// - clod.material.displacement.v1: work graph culling with Reyes, Reyes split, Reyes patch, deep visibility and shadow raster.
	// - clod.material.displacement.terrain.v1: work graph culling with Reyes, Reyes patch, deep visibility and shadow raster.
	// - clod.material.resolve.v1: deep visibility resolve, hardware raster, Reyes split.
	// - clod.material.resolve.compact.v1: Reyes patch and deep visibility raster.
	void RegisterBrCLodShaderInterfaces(org::modules::IShaderInterfaceService& service)
	{
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterial, "host/clod_material.hlsli", {
			Srv(Builtin::PerMaterialDataBuffer),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialRaster, "host/clod_material_raster.hlsli", {
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialRay, "host/clod_material_ray.hlsli", {
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialDisplacement, "host/clod_material_displacement.hlsli", {
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		// The terrain material (layers, sets, regions, weights), its runtime virtual texture (page table, atlases, height cache),
		// and the virtual texture's page requests and statistics, which displacement writes.
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialDisplacementTerrain, "host/clod_material_displacement.hlsli", {
			Srv(Builtin::PerMaterialOpenPBRDataBuffer),
			Srv(Builtin::Terrain::Sets),
			Srv(Builtin::Terrain::Layers),
			Srv(Builtin::Terrain::StochasticLayers),
			Srv(Builtin::Terrain::LayerRefs),
			Srv(Builtin::Terrain::Regions),
			Srv(Builtin::Terrain::WeightBlocks),
			Srv(Builtin::Terrain::RvtInfo),
			Srv(Builtin::Terrain::RvtClipInfos),
			Srv(Builtin::Terrain::RvtPageTable),
			Srv(Builtin::Terrain::RvtPageKeys),
			Srv(Builtin::Terrain::RvtPhysicalPageOwner),
			Srv(Builtin::Terrain::RvtPhysicalPageAtlas),
			Srv(Builtin::Terrain::RvtHeightResidentCache),
			Srv(Builtin::Terrain::RvtHeightAtlas),
			Srv(Builtin::Terrain::RvtAlbedoAtlas),
			Srv(Builtin::Terrain::RvtNormalAtlas),
			Srv(Builtin::Terrain::RvtMaterialAtlas),
			Uav(Builtin::Terrain::RvtRequestMasks),
			Uav(Builtin::Terrain::RvtRequestList),
			Uav(Builtin::Terrain::RvtCounters),
			Uav(Builtin::Terrain::RvtStats),
		}));
		// No interface file yet: CLod's clodResolveCommon.hlsli and utilities.hlsli read these directly (stage 5).
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialResolve, "", {
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(Builtin::PerMaterialOpenPBRDataBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialResolveCompact, "", {
			Srv(kPerMaterialEvalDataBuffer),
		}));
	}

	org::ModuleBindings MakeBrCLodBindings()
	{
		org::ModuleBindings bindings;
		bindings.strict = false;
#define BR_CLOD_BIND(constant, host) bindings.resources.emplace(std::string(#constant), std::string(host));
		BR_CLOD_RESOURCE_NAMES(BR_CLOD_BIND)
#undef BR_CLOD_BIND
		return bindings;
	}

#undef BR_CLOD_RESOURCE_NAMES

} // namespace br::render
