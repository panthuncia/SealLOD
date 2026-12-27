#include "Integrations/CLod/BrCLodBindings.h"

#include <algorithm>
#include <initializer_list>
#include <string>
#include <utility>

#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include "BuiltinResources.h"
#include "Resources/GloballyIndexedResource.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <ORGClusterLOD/Runtime/CLodAnchors.h>
#include <ORGClusterLOD/Runtime/CLodHost.h>
#include <ORGClusterLOD/Runtime/CLodShaderInterfaces.h>

#include "Integrations/DepthPyramid/BrDepthPyramid.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Integrations/Materials/Programs/BrProgramHostInterface.h"
#include "Integrations/Materials/Programs/BrProviderResources.h"
#include <ORGMaterials/ClosureLighting.h>

namespace br::render {

	namespace {
		// Every CLod resource name with the renderer's graph name for it: X(constant, host name). The constant's qualified name is
		// its logical name. Two names have no generated Builtin entry and were always literals in the renderer: they are
		// spelled out here.
#define BR_CLOD_RESOURCE_NAMES(X) \
	X(org::clod::res::MeshTemplates, Builtin::PerMeshInstanceBuffer) \
	X(org::clod::res::Frame, kBrCLodFrameResource) \
	X(org::clod::res::Groups, Builtin::CLod::Groups) \
	X(org::clod::res::GroupPageMap, Builtin::CLod::GroupPageMap) \
	X(org::clod::res::Segments, Builtin::CLod::Segments) \
	X(org::clod::res::MeshMetadata, Builtin::CLod::MeshMetadata) \
	X(org::clod::res::Nodes, Builtin::CLod::Nodes) \
	X(org::clod::res::NodeSkinningInfos, Builtin::CLod::NodeSkinningInfos) \
	X(org::clod::res::NodeBoneIndices, Builtin::CLod::NodeBoneIndices) \
	X(org::clod::res::AssemblyTransforms, Builtin::CLod::AssemblyTransforms) \
	X(org::clod::res::AssemblyInstances, Builtin::CLod::AssemblyInstances) \
	X(org::clod::res::AssemblyMaterialBases, Builtin::CLod::AssemblyMaterialBases) \
	X(org::clod::res::LinkTargets, Builtin::CLod::LinkTargets) \
	X(org::clod::res::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemaps) \
	X(org::clod::res::AssemblyBoneRemapIndices, Builtin::CLod::AssemblyBoneRemapIndices) \
	X(org::clod::res::PageTable, Builtin::CLod::PageTable) \
	X(org::clod::res::LevelInfos, std::string_view{ "Builtin::CLod::LevelInfos" }) \
	X(org::clod::res::StreamingLoadCounter, Builtin::CLod::StreamingLoadCounter) \
	X(org::clod::res::StreamingLoadRequestKeys, Builtin::CLod::StreamingLoadRequestKeys) \
	X(org::clod::res::StreamingLoadRequests, Builtin::CLod::StreamingLoadRequests) \
	X(org::clod::res::StreamingTouchedGroups, Builtin::CLod::StreamingTouchedGroups) \
	X(org::clod::res::StreamingTouchedGroupsBits, Builtin::CLod::StreamingTouchedGroupsBits) \
	X(org::clod::res::StreamingTouchedGroupsCounter, Builtin::CLod::StreamingTouchedGroupsCounter) \
	X(org::clod::res::StreamingNonResidentBits, Builtin::CLod::StreamingNonResidentBits) \
	X(org::clod::res::StreamingRuntimeState, Builtin::CLod::StreamingRuntimeState) \
	X(org::vsm::res::ClipmapInfo, Builtin::Shadows::VsmClipmapInfo) \
	X(org::vsm::res::PhysicalPages, Builtin::Shadows::VsmPhysicalPages) \
	X(org::vsm::res::PageTable, Builtin::Shadows::VsmPageTable) \
	X(org::vsm::res::PhysicalPageInfo, Builtin::Shadows::VsmPhysicalPageInfo) \
	X(org::vsm::res::Stats, Builtin::Shadows::VsmStats) \
	X(org::vsm::res::ReceiverHistory, Builtin::Shadows::VsmReceiverHistory) \
	X(org::vsm::res::ReceiverRequests, Builtin::Shadows::VsmReceiverRequests) \
	X(org::vsm::res::Frame, Builtin::Shadows::VsmFrame) \
	X(org::vsm::res::SliceCameras, Builtin::Shadows::VsmSliceCameras) \
	X(org::vsm::res::ViewSlices, Builtin::Shadows::VsmViewSlices) \
	X(org::clod::rt::BlasCache, Builtin::RayTracing::BlasCache) \
	X(org::clod::rt::BlasData, Builtin::RayTracing::BlasData) \
	X(org::clod::rt::ClasInfo, Builtin::RayTracing::ClasInfo) \
	X(org::clod::rt::ClasPool, Builtin::RayTracing::ClasPool) \
	X(org::clod::rt::InstanceRows, Builtin::RayTracing::InstanceRows) \
	X(org::clod::rt::MicromapArrays, Builtin::RayTracing::MicromapArrays) \
	X(org::clod::rt::Tlas, Builtin::RayTracing::Tlas) \
	X(org::clod::in::view::Cameras, Builtin::CameraBuffer) \
	X(org::clod::in::view::PrimaryVisibility, Builtin::PrimaryCamera::VisibilityTexture) \
	X(org::clod::in::scene::DrawRecords, Builtin::InstanceDrawRecordBuffer) \
	X(org::clod::in::scene::InstanceTransforms, Builtin::PerInstanceTransformBuffer) \
	X(org::clod::in::scene::SkinnedAssemblyPlacements, Builtin::SkinnedAssemblyPlacements) \
	X(org::clod::in::deformation::SkinningInstances, Builtin::SkeletonResources::SkinningInstanceInfo) \
	X(org::clod::in::deformation::BoneTransforms, Builtin::SkeletonResources::BoneTransforms) \
	X(org::clod::in::deformation::InverseSkinMatrices, Builtin::SkeletonResources::InverseSkinMatrices) \
	/* Procedural wind's export: not in the generated Builtin table (ProceduralWind's BrWindBindings.h names it). */ \
	X(org::clod::in::deformation::WindSkeletonMembership, std::string_view{ "Builtin::DynamicWind::VisibleSkeletonMembership" }) \
\
	X(org::clod::in::outputs::HDRColor, Builtin::Color::HDRColorTarget) \
	X(org::clod::in::outputs::ProjectedDepth, Builtin::PrimaryCamera::ProjectedDepthTexture) \
	X(org::clod::in::outputs::DeviceDepth, Builtin::Surface::DeviceDepth) \
	X(org::clod::in::outputs::DebugVisualization, Builtin::DebugVisualization)

		// Every constant's logical name ends with its C++ name.
		constexpr std::string_view LastNamePart(std::string_view name) { return name.substr(name.rfind(':') + 1); }
#define BR_CLOD_CHECK_HOST_NAME(constant, host) \
	static_assert(LastNamePart(constant) == LastNamePart(#constant), #constant " holds another constant's logical name");
		BR_CLOD_RESOURCE_NAMES(BR_CLOD_CHECK_HOST_NAME)
#undef BR_CLOD_CHECK_HOST_NAME

		using org::modules::ShaderInterface;
		using org::modules::ShaderInterfaceAccess;
		using org::modules::ShaderInterfaceResource;

		ShaderInterfaceResource Srv(std::string_view name) { return { .name = std::string(name), .access = ShaderInterfaceAccess::ShaderResource }; }
		ShaderInterfaceResource OptionalSrv(std::string_view name) {
			return { .name = std::string(name), .access = ShaderInterfaceAccess::ShaderResource, .optional = true };
		}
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

	// Each list is what the renderer's implementation of a CLod material interface reads (whole resources, the default view). Two
	// interfaces a pass uses may list the same resource; the pass declares it once. The scene and skinning data are not here: CLod
	// imports them (CLodIn::Scene, CLodIn::Deformation, bound in BR_CLOD_RESOURCE_NAMES), and include/clodHostScene.hlsli and
	// include/clodHostDeformation.hlsli read them by the renderer's names. Which pass uses which (CLodShaderInterfaces.h has the
	// HLSL each covers):
	// The material interfaces all read the material records (Builtin::PerMeshBuffer, clodHostMaterial.hlsli) and the renderer's
	// per-frame constants (texture tables, displacement fades, resolve and normal spread settings):
	// - clod.material: ray tracing CLAS build, Reyes raster work build.
	// - clod.material.raster: compute culling, work graph culling, hardware and software raster, raster bucket histogram and
	//   compaction, Reyes classification; ray traced visibility declares only its reads.
	// - clod.material.ray: ray tracing TLAS build (with clod.material and clod.material.raster).
	// - clod.material.displacement: work graph culling with Reyes, Reyes split, Reyes patch, deep visibility and shadow raster
	//   (with the provider resource sets the programs read: the terrain program's displacement slice reads the terrain module's
	//   sampling; OP8.2, BrProviderResources.h).
	// - clod.material.resolve: deep visibility resolve, hardware raster, Reyes split.
	// With the program table's displacement dispatch (stage 4c2; clodProgramDisplacement.hlsli), the rows' program displacement
	// and what a program's displacement reads: the program host's point resources (BrProgramHostInterface.h) and the provider
	// resource sets the passes declare now (BrProviderResources.h, OP8.2; the terrain program's height node reads the terrain
	// module's frame, material rows and RVT). The RVT's entries are optional, so a graph with the terrain RVT off builds its
	// Reyes passes without them.
	void RegisterBrCLodDisplacementInterface(org::modules::IShaderInterfaceService& service)
	{
		ShaderInterface displacement = MakeInterface(org::clod::kShaderInterfaceMaterialDisplacement, "CLodHost/clod_material_displacement.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(kPerMaterialCoverageBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		});
		for (auto& resource : BrProgramHostPointResources()) displacement.resources.push_back(std::move(resource));
		for (auto& resource : BrProviderResourceList(*BrProviderResources())) {
			const bool listed = std::ranges::any_of(displacement.resources, [&](const auto& have) { return have.name == resource.name; });
			if (!listed) displacement.resources.push_back(std::move(resource));
		}
		service.RegisterInterface(std::move(displacement));
	}

	void RefreshBrCLodDisplacementInterface() { RegisterBrCLodDisplacementInterface(org::clod::CLodShaderInterfaceService()); }

	// What a coverage dispatch's raster buckets declare beyond the program host (the hit tests declare the same: BrCLodHost.cpp):
	// the requested provider resource sets' resources (BrProviderResources.h) while there is a coverage dispatch, else none.
	static std::vector<org::modules::ShaderInterfaceResource> BrCoverageProviderResources() {
		// Only with a coverage dispatch: no programmable coverage, nothing (the passes of a scene without one declare what they did).
		if (!BrMaterialCoverageDispatchTarget()) return {};
		return BrProviderResourceList(*BrProviderResources());
	}

	// A programmable coverage's raster buckets (OP6.3b; include/materials/clodHostRasterMaterial.hlsli) evaluate the program's
	// coverage slice in the rasterizers: the program host's resources (BrProgramHostInterface.h) but its footprint feedback,
	// which a coverage test does not report, and the provider resource sets (OP9.2: a coverage reading a record list or a
	// view reads it in the rasterizers as in the hit tests) while there is a coverage dispatch.
	void RegisterBrCLodRasterInterface(org::modules::IShaderInterfaceService& service) {
		ShaderInterface raster = MakeInterface(org::clod::kShaderInterfaceMaterialRaster, "CLodHost/clod_material_raster.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(kPerMaterialCoverageBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
			Srv(program_res::BucketFlags),
		});
		for (const auto& resource : BrProgramHostInterface().resources)
			if (resource.name != program_res::Footprints) raster.resources.push_back(resource);
		for (auto& resource : BrCoverageProviderResources()) {
			const bool listed = std::ranges::any_of(raster.resources, [&](const auto& have) { return have.name == resource.name; });
			if (!listed) raster.resources.push_back(std::move(resource));
		}
		service.RegisterInterface(std::move(raster));
	}

	void RefreshBrCLodRasterInterface() { RegisterBrCLodRasterInterface(org::clod::CLodShaderInterfaceService()); }

	void RegisterBrCLodShaderInterfaces(org::modules::IShaderInterfaceService& service)
	{
		// The program host (org::materials::kProgramHostInterface), which the material interfaces below list.
		RegisterBrMaterialsShaderInterfaces(service);
		// ClodHostRasterBucket's forward bucket remap (stage 6) reads the program table's ForwardBuckets and BucketFlags.
		service.RegisterInterface(MakeInterface(org::clod::kShaderInterfaceMaterial, "CLodHost/clod_material.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(kPerMaterialCoverageBuffer),
			Srv(program_res::RowRecords),
			Srv(program_res::BucketFlags),
		}));
		RegisterBrCLodRasterInterface(service);
		service.RegisterInterface(MakeInterface(org::clod::kShaderInterfaceMaterialRay, "CLodHost/clod_material_ray.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(kPerMaterialCoverageBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		RegisterBrCLodDisplacementInterface(service);
		// The host's resolve reads (clod_material_resolve.hlsli) and utilities.hlsli read these directly.
		service.RegisterInterface(MakeInterface(org::clod::kShaderInterfaceMaterialResolve, "CLodHost/clod_material_resolve.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(kPerMaterialCoverageBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		// What BR's lightFragmentColor reads (lights and their grid, the environment, the OpenPBR energy tables, blue noise), with
		// the access the passes have always declared them with: whole resources, the default view, except the OpenPBR dielectric
		// energy table, a texture array the lighting samples through a full array view. Not listed, because the passes declare
		// them under their own contracts: the frame constants and cameras, and the virtual shadow map when shadows are on.
		{
			ShaderInterface shade = MakeInterface(org::clod::kShaderInterfaceMaterialShade, "CLodHost/clod_material_shade.hlsli", {
				Srv(Builtin::Light::BufferGroup),
				Srv(Builtin::Environment::PrefilteredCubemapsGroup),
				Srv(Builtin::Environment::InfoBuffer),
				Srv(Builtin::Environment::IrradianceSHBuffer),
				Srv(Builtin::Light::ActiveLightIndices),
				Srv(Builtin::Light::InfoBuffer),
				Srv(Builtin::Light::DirectionalLightCascadeBuffer),
				// Without clustered lighting the graph has no light grid, and lighting.hlsli loops over the light list instead: the
				// shading pipelines are compiled for the attached graph's PSO_CLUSTERED_LIGHTING (BrShadingDefines).
				OptionalSrv(Builtin::Light::GridCells),
				OptionalSrv(Builtin::Light::GridIndices),
				Srv(Builtin::Noise::BlueNoise2D),
				// D160: the opaque background a thick specular transmission refracts (TransmissionBackgroundPass.h).
				Srv(Builtin::Color::TransmissionBackground),
			});
			// Surfaces are lit through the shared slab closure API (include/materials/clodHostShade.hlsli): the closure tables.
			for (const std::string_view table : ::org::materials::ClosureTableNames()) shade.resources.push_back(Srv(table));
			// A blended program's forward bucket (stage 6; include/materials/clodHostProgramSurface.hlsli) evaluates the program's
			// kernel in the AVBOIT passes: the program host's resources (BrProgramHostInterface.h). Listed here, not under the
			// resolve interface, so only the passes that shade a transparent surface declare them.
			for (const auto& resource : BrProgramHostInterface().resources) shade.resources.push_back(resource);
			service.RegisterInterface(std::move(shade));
		}
	}

	org::ModuleBindings MakeBrCLodBindings()
	{
		org::ModuleBindings bindings;
		bindings.strict = false;
#define BR_CLOD_BIND(constant, host) bindings.resources.emplace(std::string(constant), std::string(host));
		BR_CLOD_RESOURCE_NAMES(BR_CLOD_BIND)
#undef BR_CLOD_BIND
		// The depth pyramid CLod's culling follows: the renderer's (MakeBrDepthPyramidExtension).
		bindings.anchors.emplace(std::string(org::clod::kAnchorDepthPyramidPhase1), std::string(kDepthPyramidPhase1PassName));
		bindings.anchors.emplace(std::string(org::clod::kAnchorDepthPyramidPhase2), std::string(kDepthPyramidPhase2PassName));
		// The renderer's passes around CLod's visibility raster.
		bindings.anchors.emplace(std::string(org::clod::kAnchorVisibilityClear), "ClearVisibilityBufferPass");
		bindings.anchors.emplace(std::string(org::clod::kAnchorVisibilityRead), "MaterialHistogramPass");
		bindings.anchors.emplace(std::string(org::clod::kAnchorLighting), "DeferredShadingPass");
		return bindings;
	}

#undef BR_CLOD_RESOURCE_NAMES

} // namespace br::render
