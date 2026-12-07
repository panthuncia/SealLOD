#include <Terrain/Terrain.h>
#include "Integrations/CLod/BrCLodBindings.h"

#include <initializer_list>
#include <string>
#include <utility>

#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include "BuiltinResources.h"
#include "Resources/GloballyIndexedResource.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include <CLod/Runtime/CLodAnchors.h>
#include <CLod/Runtime/CLodShaderInterfaces.h>

#include "Integrations/DepthPyramid/BrDepthPyramid.h"

namespace br::render {

	namespace {
		// Every CLod resource name with the renderer's graph name for it: X(constant, host name). The constant's qualified name is
		// its logical name. Two names have no generated Builtin entry and were always literals in the renderer: they are
		// spelled out here.
#define BR_CLOD_RESOURCE_NAMES(X) \
	X(CLod::MeshTemplates, Builtin::PerMeshInstanceBuffer) \
	X(CLod::Frame, kBrCLodFrameResource) \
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
	X(Vsm::ClipmapInfo, Builtin::Shadows::VsmClipmapInfo) \
	X(Vsm::PhysicalPages, Builtin::Shadows::VsmPhysicalPages) \
	X(Vsm::PageTable, Builtin::Shadows::VsmPageTable) \
	X(Vsm::PhysicalPageInfo, Builtin::Shadows::VsmPhysicalPageInfo) \
	X(Vsm::Stats, Builtin::Shadows::VsmStats) \
	X(Vsm::ReceiverHistory, Builtin::Shadows::VsmReceiverHistory) \
	X(Vsm::Frame, Builtin::Shadows::VsmFrame) \
	X(Vsm::SliceCameras, Builtin::Shadows::VsmSliceCameras) \
	X(Vsm::ViewSlices, Builtin::Shadows::VsmViewSlices) \
	X(CLodRt::BlasCache, Builtin::RayTracing::BlasCache) \
	X(CLodRt::BlasData, Builtin::RayTracing::BlasData) \
	X(CLodRt::ClasInfo, Builtin::RayTracing::ClasInfo) \
	X(CLodRt::ClasPool, Builtin::RayTracing::ClasPool) \
	X(CLodRt::InstanceRows, Builtin::RayTracing::InstanceRows) \
	X(CLodRt::MicromapArrays, Builtin::RayTracing::MicromapArrays) \
	X(CLodRt::Tlas, Builtin::RayTracing::Tlas) \
	X(CLodIn::View::Cameras, Builtin::CameraBuffer) \
	X(CLodIn::View::PrimaryVisibility, Builtin::PrimaryCamera::VisibilityTexture) \
\
	X(CLodIn::Outputs::HDRColor, Builtin::Color::HDRColorTarget) \
	X(CLodIn::Outputs::ProjectedDepth, Builtin::PrimaryCamera::ProjectedDepthTexture) \
	X(CLodIn::Outputs::DeviceDepth, Builtin::Surface::DeviceDepth) \
	X(CLodIn::Outputs::DebugVisualization, Builtin::DebugVisualization)

		// Every constant holds either its logical name (its qualified C++ name: CLod's own resources) or the renderer's name for it
		// (CLodIn, read only through the renderer's shader interface implementations).
#define BR_CLOD_CHECK_HOST_NAME(constant, host) 	static_assert((constant) == std::string_view{ #constant } || (constant) == (host), #constant " is neither its logical nor the renderer's name");
		BR_CLOD_RESOURCE_NAMES(BR_CLOD_CHECK_HOST_NAME)
#undef BR_CLOD_CHECK_HOST_NAME

		using org::modules::ShaderInterface;
		using org::modules::ShaderInterfaceAccess;
		using org::modules::ShaderInterfaceResource;

		// Not in the generated Builtin table; the renderer's materials register it under this literal.
		constexpr std::string_view kPerMaterialEvalDataBuffer = "Builtin::PerMaterialEvalDataBuffer";
		// Not in the generated Builtin table either; procedural wind registers it under this literal.
		constexpr std::string_view kWindSkeletonMembership = "Builtin::DynamicWind::VisibleSkeletonMembership";

		ShaderInterfaceResource Srv(std::string_view name) { return { .name = std::string(name), .access = ShaderInterfaceAccess::ShaderResource }; }
		ShaderInterfaceResource Uav(std::string_view name) { return { .name = std::string(name), .access = ShaderInterfaceAccess::UnorderedAccess }; }
		ShaderInterfaceResource Cbv(std::string_view name) { return { .name = std::string(name), .access = ShaderInterfaceAccess::ConstantBuffer }; }

		ShaderInterface MakeInterface(std::string_view id, std::string_view include, std::initializer_list<ShaderInterfaceResource> resources)
		{
			ShaderInterface shaderInterface;
			shaderInterface.id = std::string(id);
			shaderInterface.include = std::string(include);
			shaderInterface.resources.assign(resources.begin(), resources.end());
			return shaderInterface;
		}
	} // namespace

	// Each list is what the renderer's implementation of the interface reads (whole resources, the default view). Two interfaces a
	// pass uses may list the same resource; the pass declares it once. Which pass uses which (CLodShaderInterfaces.h has the HLSL
	// each covers):
	// - clod.scene.v1 (include/clodHostScene.hlsli): every pass that reads the scene. The camera buffer is not here: CLod
	//   imports it by name (CLodIn::View::Cameras).
	// - clod.deformation.v1 (include/clodHostDeformation.hlsli): every pass that skins.
	// - clod.deformation.wind.v1: the wind bounds and skin caches' membership buffer, which compute culling and the software
	//   raster read through a root constant descriptor index when a cache is on.
	// The material interfaces all read the material records (Builtin::PerMeshBuffer, clodHostMaterial.hlsli) and the renderer's
	// per-frame constants (texture tables, displacement fades, resolve and normal spread settings):
	// - clod.material.v1: ray tracing CLAS build, Reyes raster work build.
	// - clod.material.raster.v1: compute culling, work graph culling, hardware and software raster, raster bucket histogram and
	//   compaction, Reyes classification; ray traced visibility declares only its reads.
	// - clod.material.ray.v1: ray tracing TLAS build (with clod.material.v1 and clod.material.raster.v1).
	// - clod.material.displacement.v1: work graph culling with Reyes, Reyes split, Reyes patch, deep visibility and shadow raster.
	// - clod.material.displacement.terrain.v1: work graph culling with Reyes, Reyes patch, deep visibility and shadow raster.
	// - clod.material.resolve.v2: deep visibility resolve, hardware raster, Reyes split.
	// - clod.material.resolve.compact.v1: Reyes patch and deep visibility raster.
	void RegisterBrCLodShaderInterfaces(org::modules::IShaderInterfaceService& service)
	{
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceScene, "host/clod_scene.hlsli", {
			Srv(Builtin::InstanceDrawRecordBuffer),
			Srv(Builtin::PerInstanceTransformBuffer),
			Srv(Builtin::SkinnedAssemblyPlacements),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceDeformation, "host/clod_deformation.hlsli", {
			Srv(Builtin::SkeletonResources::BoneTransforms),
			Srv(Builtin::SkeletonResources::InverseSkinMatrices),
			Srv(Builtin::SkeletonResources::SkinningInstanceInfo),
			Srv(Builtin::InstanceDrawRecordBuffer),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceDeformationWind, "", {
			Srv(kWindSkeletonMembership),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterial, "host/clod_material.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialRaster, "host/clod_material_raster.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialRay, "host/clod_material_ray.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialDisplacement, "host/clod_material_displacement.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		// The terrain module's frame and material rows (layers, sets, regions, weights), its runtime virtual texture (page table,
		// atlases, height cache), and the virtual texture's page requests and statistics, which displacement writes.
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialDisplacementTerrain, "host/clod_material_displacement.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialOpenPBRDataBuffer),
			Cbv(terrain::res::Frame),
			Srv(terrain::res::Sets),
			Srv(terrain::res::Layers),
			Srv(terrain::res::StochasticLayers),
			Srv(terrain::res::LayerRefs),
			Srv(terrain::res::Regions),
			Srv(terrain::res::WeightBlocks),
			Srv(terrain::res::RvtInfo),
			Srv(terrain::res::RvtClipInfos),
			Srv(terrain::res::RvtPageTable),
			Srv(terrain::res::RvtPageKeys),
			Srv(terrain::res::RvtPhysicalPageOwner),
			Srv(terrain::res::RvtPhysicalPageAtlas),
			Srv(terrain::res::RvtHeightResidentCache),
			Srv(terrain::res::RvtHeightAtlas),
			Srv(terrain::res::RvtAlbedoAtlas),
			Srv(terrain::res::RvtNormalAtlas),
			Srv(terrain::res::RvtMaterialAtlas),
			Uav(terrain::res::RvtRequestMasks),
			Uav(terrain::res::RvtRequestList),
			Uav(terrain::res::RvtCounters),
			Uav(terrain::res::RvtStats),
		}));
		// BR's resolve family (include/materials/clodResolveCommon.hlsli) and utilities.hlsli read these directly.
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialResolve, "host/clod_material_resolve.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(Builtin::PerMaterialOpenPBRDataBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		// What BR's lightFragmentColor reads (lights and their grid, the environment, the OpenPBR energy tables, blue noise), with
		// the access the passes have always declared them with: whole resources, the default view, except the OpenPBR dielectric
		// energy table, a texture array the lighting samples through a full array view. Not listed, because the passes declare
		// them under their own contracts: the frame constants and cameras, and the virtual shadow map when shadows are on.
		{
			ShaderInterface shade = MakeInterface(clod::kShaderInterfaceMaterialShade, "host/clod_material_shade.hlsli", {
				Srv(Builtin::Light::BufferGroup),
				Srv(Builtin::Environment::PrefilteredCubemapsGroup),
				Srv(Builtin::Environment::InfoBuffer),
				Srv(Builtin::Light::ActiveLightIndices),
				Srv(Builtin::Light::InfoBuffer),
				Srv(Builtin::Light::DirectionalLightCascadeBuffer),
				Srv(Builtin::Light::GridCells),
				Srv(Builtin::Light::GridIndices),
				Srv(Builtin::OpenPBR::FuzzLTC),
				Srv(Builtin::OpenPBR::IdealMetalEnergyComplement),
				Srv(Builtin::OpenPBR::IdealMetalAverageEnergyComplement),
				Srv(Builtin::OpenPBR::OpaqueDielectricAverageEnergyComplement),
				Srv(Builtin::Noise::BlueNoise2D),
			});
			ShaderInterfaceResource dielectricEnergy = Srv(Builtin::OpenPBR::OpaqueDielectricEnergyComplement);
			dielectricEnergy.viewType = static_cast<uint32_t>(org::SRVViewType::Texture2DArrayFull);
			shade.resources.push_back(std::move(dielectricEnergy));
			service.RegisterInterface(std::move(shade));
		}
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialResolveCompact, "", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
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
		// The depth pyramid CLod's culling follows: the renderer's (MakeBrDepthPyramidExtension).
		bindings.anchors.emplace(std::string(clod::kAnchorDepthPyramidPhase1), std::string(kDepthPyramidPhase1PassName));
		bindings.anchors.emplace(std::string(clod::kAnchorDepthPyramidPhase2), std::string(kDepthPyramidPhase2PassName));
		return bindings;
	}

#undef BR_CLOD_RESOURCE_NAMES

} // namespace br::render
