#include <Terrain/Terrain.h>
#include "Integrations/CLod/BrCLodBindings.h"

#include <initializer_list>
#include <string>
#include <utility>

#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include "BuiltinResources.h"
#include "Resources/GloballyIndexedResource.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <CLod/Runtime/CLodAnchors.h>
#include <CLod/Runtime/CLodShaderInterfaces.h>

#include "Integrations/DepthPyramid/BrDepthPyramid.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include <Materials/ClosureLighting.h>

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
	X(CLodIn::Scene::DrawRecords, Builtin::InstanceDrawRecordBuffer) \
	X(CLodIn::Scene::InstanceTransforms, Builtin::PerInstanceTransformBuffer) \
	X(CLodIn::Scene::SkinnedAssemblyPlacements, Builtin::SkinnedAssemblyPlacements) \
	X(CLodIn::Deformation::SkinningInstances, Builtin::SkeletonResources::SkinningInstanceInfo) \
	X(CLodIn::Deformation::BoneTransforms, Builtin::SkeletonResources::BoneTransforms) \
	X(CLodIn::Deformation::InverseSkinMatrices, Builtin::SkeletonResources::InverseSkinMatrices) \
	/* Procedural wind's export: not in the generated Builtin table (ProceduralWind's BrWindBindings.h names it). */ \
	X(CLodIn::Deformation::WindSkeletonMembership, std::string_view{ "Builtin::DynamicWind::VisibleSkeletonMembership" }) \
\
	X(CLodIn::Outputs::HDRColor, Builtin::Color::HDRColorTarget) \
	X(CLodIn::Outputs::ProjectedDepth, Builtin::PrimaryCamera::ProjectedDepthTexture) \
	X(CLodIn::Outputs::DeviceDepth, Builtin::Surface::DeviceDepth) \
	X(CLodIn::Outputs::DebugVisualization, Builtin::DebugVisualization)

		// Every constant holds its logical name, its qualified C++ name.
#define BR_CLOD_CHECK_HOST_NAME(constant, host) 	static_assert((constant) == std::string_view{ #constant }, #constant " is not its logical name");
		BR_CLOD_RESOURCE_NAMES(BR_CLOD_CHECK_HOST_NAME)
#undef BR_CLOD_CHECK_HOST_NAME

		using org::modules::ShaderInterface;
		using org::modules::ShaderInterfaceAccess;
		using org::modules::ShaderInterfaceResource;

		// Not in the generated Builtin table; the renderer's materials register it under this literal.
		constexpr std::string_view kPerMaterialEvalDataBuffer = "Builtin::PerMaterialEvalDataBuffer";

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
	// - clod.material.displacement: work graph culling with Reyes, Reyes split, Reyes patch, deep visibility and shadow raster.
	// - clod.material.displacement.terrain: work graph culling with Reyes, Reyes patch, deep visibility and shadow raster.
	// - clod.material.resolve.v3: deep visibility resolve, hardware raster, Reyes split.
	// - clod.material.resolve.compact: Reyes patch and deep visibility raster.
	void RegisterBrCLodShaderInterfaces(org::modules::IShaderInterfaceService& service)
	{
		// ClodHostRasterBucket's forward bucket remap (stage 6) reads the program table's ForwardBuckets and BucketFlags.
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterial, "CLodHost/clod_material.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(kPerMaterialCoverageBuffer),
			Srv(program_res::ForwardBuckets),
			Srv(program_res::BucketFlags),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialRaster, "CLodHost/clod_material_raster.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(kPerMaterialCoverageBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
			Srv(program_res::ForwardBuckets),
			Srv(program_res::BucketFlags),
		}));
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialRay, "CLodHost/clod_material_ray.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(kPerMaterialCoverageBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		// With the program table's displacement dispatch (stage 4c2; clodProgramDisplacement.hlsli), the rows' program
		// displacement and what a program's displacement reads.
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialDisplacement, "CLodHost/clod_material_displacement.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(kPerMaterialCoverageBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
			Srv(program_res::Displacement),
			Srv(program_res::Rows),
			Srv(program_res::Constants),
			Srv(program_res::Spans),
			Srv(program_res::DynamicOffsets),
			Srv(program_res::Dynamic),
		}));
		// The host's mesh and material rows, and what sampling the terrain module (Plugins/Terrain) reads and writes: its frame,
		// material rows and runtime virtual texture, from the module itself (terrain::SamplingInterfaceResources).
		// The RVT's entries are optional, so a graph with the terrain RVT off builds its Reyes passes without them.
		{
			ShaderInterface terrainDisplacement = MakeInterface(clod::kShaderInterfaceMaterialDisplacementTerrain,
				"CLodHost/clod_material_displacement.hlsli", {
					Srv(Builtin::PerMeshBuffer),
					Cbv(Builtin::PerFrameBuffer),
					Srv(Builtin::PerMaterialOpenPBRDataBuffer),
				});
			for (auto& resource : terrain::SamplingInterfaceResources(true)) terrainDisplacement.resources.push_back(std::move(resource));
			service.RegisterInterface(std::move(terrainDisplacement));
		}
		// BR's resolve family (include/materials/clodResolveCommon.hlsli) and utilities.hlsli read these directly.
		service.RegisterInterface(MakeInterface(clod::kShaderInterfaceMaterialResolve, "CLodHost/clod_material_resolve.hlsli", {
			Srv(Builtin::PerMeshBuffer),
			Cbv(Builtin::PerFrameBuffer),
			Srv(Builtin::PerMaterialDataBuffer),
			Srv(kPerMaterialCoverageBuffer),
			Srv(Builtin::PerMaterialOpenPBRDataBuffer),
			Srv(Builtin::Material::TextureStreamingMetadataBuffer),
			Uav(Builtin::Material::TextureStreamingFeedbackBuffer),
		}));
		// What BR's lightFragmentColor reads (lights and their grid, the environment, the OpenPBR energy tables, blue noise), with
		// the access the passes have always declared them with: whole resources, the default view, except the OpenPBR dielectric
		// energy table, a texture array the lighting samples through a full array view. Not listed, because the passes declare
		// them under their own contracts: the frame constants and cameras, and the virtual shadow map when shadows are on.
		{
			ShaderInterface shade = MakeInterface(clod::kShaderInterfaceMaterialShade, "CLodHost/clod_material_shade.hlsli", {
				Srv(Builtin::Light::BufferGroup),
				Srv(Builtin::Environment::PrefilteredCubemapsGroup),
				Srv(Builtin::Environment::InfoBuffer),
				Srv(Builtin::Environment::IrradianceSHBuffer),
				Srv(Builtin::Light::ActiveLightIndices),
				Srv(Builtin::Light::InfoBuffer),
				Srv(Builtin::Light::DirectionalLightCascadeBuffer),
				Srv(Builtin::Light::GridCells),
				Srv(Builtin::Light::GridIndices),
				Srv(Builtin::Noise::BlueNoise2D),
			});
			// Surfaces are lit through the shared slab closure API (include/materials/clodHostShade.hlsli): the closure tables.
			// Surfaces are built from the material (BuildSlabMaterialSurface), so the slab rows too: a registered kind's record.
			for (const std::string_view table : ::materials::ClosureTableNames()) shade.resources.push_back(Srv(table));
			for (const std::string_view row : ::materials::ClosureMaterialRowNames()) shade.resources.push_back(Srv(row));
			// A blended program's forward bucket (stage 6; include/materials/clodHostProgramSurface.hlsli) evaluates the program's
			// kernel in the AVBOIT passes: the program table's binding, instance and footprint data. Listed here, not under the
			// resolve interface, so only the passes that shade a transparent surface declare them.
			for (const char* name : { program_res::Bindings, program_res::Rows, program_res::Constants, program_res::Spans,
					 program_res::DynamicOffsets, program_res::Dynamic, program_res::InstanceRecords })
				shade.resources.push_back(Srv(name));
			shade.resources.push_back(Uav(program_res::Footprints));
			// The fixed branch's count of what it shades (stage 14a; include/materials/oldPathCounters.hlsli).
			shade.resources.push_back(Uav(program_res::OldPathCounters));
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
		// The renderer's passes around CLod's visibility raster.
		bindings.anchors.emplace(std::string(clod::kAnchorVisibilityClear), "ClearVisibilityBufferPass");
		bindings.anchors.emplace(std::string(clod::kAnchorVisibilityRead), "MaterialHistogramPass");
		bindings.anchors.emplace(std::string(clod::kAnchorLighting), "DeferredShadingPass");
		return bindings;
	}

#undef BR_CLOD_RESOURCE_NAMES

} // namespace br::render
