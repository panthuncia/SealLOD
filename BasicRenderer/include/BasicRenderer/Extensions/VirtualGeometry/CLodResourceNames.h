#pragma once

#include <string_view>

// The graph resource names the CLod runtime uses, in one place. CLod's C++ names resources only through these constants.
//
// - CLod, CLodVsm and CLodRt are the resources CLod owns (it makes and registers them): the geometry tables and streaming
//   state, the directional virtual shadow map's, and the ray tracing scene's.
// - CLodIn are the host resources CLod imports, in one nested namespace per contract (Scene, View, Deformation, Material,
//   TransparentShading, Outputs). Their values are the host's names.
//
// Today (C7 stage 3a) every value is still the host's exact name, so nothing a pass declares, registers or binds changes.
// Stage 3b flips the values to logical names ("CLod::Groups", "CLodIn::Material::Terrain::RvtInfo") together with the HLSL
// slot names, and the host's bindings (MakeBrCLodBindings) map them back. The logical name of a constant is its qualified
// C++ name.

namespace CLod {
	inline constexpr std::string_view Offsets = "Builtin::CLod::Offsets";
	inline constexpr std::string_view Groups = "Builtin::CLod::Groups";
	inline constexpr std::string_view GroupChunks = "Builtin::CLod::GroupChunks";
	inline constexpr std::string_view GroupPageMap = "Builtin::CLod::GroupPageMap";
	inline constexpr std::string_view Segments = "Builtin::CLod::Segments";
	inline constexpr std::string_view MeshMetadata = "Builtin::CLod::MeshMetadata";
	inline constexpr std::string_view Nodes = "Builtin::CLod::Nodes";
	inline constexpr std::string_view NodeSkinningInfos = "Builtin::CLod::NodeSkinningInfos";
	inline constexpr std::string_view NodeBoneIndices = "Builtin::CLod::NodeBoneIndices";
	inline constexpr std::string_view AssemblyTransforms = "Builtin::CLod::AssemblyTransforms";
	inline constexpr std::string_view AssemblyInstances = "Builtin::CLod::AssemblyInstances";
	inline constexpr std::string_view AssemblyMaterialBases = "Builtin::CLod::AssemblyMaterialBases";
	inline constexpr std::string_view MaterialPalettes = "Builtin::CLod::MaterialPalettes";
	inline constexpr std::string_view AssemblyBoneRemaps = "Builtin::CLod::AssemblyBoneRemaps";
	inline constexpr std::string_view AssemblyBoneRemapIndices = "Builtin::CLod::AssemblyBoneRemapIndices";
	inline constexpr std::string_view PageTable = "Builtin::CLod::PageTable";
	// Not in the generated Builtin table: the hierarchy level infos were always named by this literal.
	inline constexpr std::string_view LevelInfos = "Builtin::CLod::LevelInfos";
	inline constexpr std::string_view StreamingLoadCounter = "Builtin::CLod::StreamingLoadCounter";
	inline constexpr std::string_view StreamingLoadRequestKeys = "Builtin::CLod::StreamingLoadRequestKeys";
	inline constexpr std::string_view StreamingLoadRequests = "Builtin::CLod::StreamingLoadRequests";
	inline constexpr std::string_view StreamingTouchedGroups = "Builtin::CLod::StreamingTouchedGroups";
	inline constexpr std::string_view StreamingTouchedGroupsBits = "Builtin::CLod::StreamingTouchedGroupsBits";
	inline constexpr std::string_view StreamingTouchedGroupsCounter = "Builtin::CLod::StreamingTouchedGroupsCounter";
	inline constexpr std::string_view StreamingNonResidentBits = "Builtin::CLod::StreamingNonResidentBits";
	inline constexpr std::string_view StreamingRuntimeState = "Builtin::CLod::StreamingRuntimeState";
} // namespace CLod

// The directional virtual shadow map's resources (the host names them Builtin::Shadows::CLod*).
namespace CLodVsm {
	inline constexpr std::string_view ClipmapInfo = "Builtin::Shadows::CLodClipmapInfo";
	inline constexpr std::string_view PhysicalPages = "Builtin::Shadows::CLodPhysicalPages";
	inline constexpr std::string_view PageTable = "Builtin::Shadows::CLodPageTable";
	inline constexpr std::string_view PageMetadata = "Builtin::Shadows::CLodPageMetadata";
	inline constexpr std::string_view Stats = "Builtin::Shadows::CLodStats";
	inline constexpr std::string_view DirectionalPageViewInfo = "Builtin::Shadows::CLodDirectionalPageViewInfo";
	inline constexpr std::string_view CompactMainCamera = "Builtin::Shadows::CLodCompactMainCamera";
	inline constexpr std::string_view CompactShadowCameras = "Builtin::Shadows::CLodCompactShadowCameras";
} // namespace CLodVsm

// The ray tracing scene's resources.
namespace CLodRt {
	inline constexpr std::string_view BlasCache = "Builtin::RayTracing::BlasCache";
	inline constexpr std::string_view BlasData = "Builtin::RayTracing::BlasData";
	inline constexpr std::string_view ClasInfo = "Builtin::RayTracing::ClasInfo";
	inline constexpr std::string_view ClasPool = "Builtin::RayTracing::ClasPool";
	inline constexpr std::string_view InstanceRows = "Builtin::RayTracing::InstanceRows";
	inline constexpr std::string_view MicromapArrays = "Builtin::RayTracing::MicromapArrays";
	inline constexpr std::string_view Tlas = "Builtin::RayTracing::Tlas";
} // namespace CLodRt

// The host resources CLod imports, grouped by the contract each belongs to. MakeCLodManifest lists, per CLod extension, the
// ones its passes use; Scene and View are what every host must give CLod, the rest is optional or interface-owned.
namespace CLodIn {
	// The host scene CLod draws (clod.scene.v1): the rows behind the host scene shader interface's tables
	// (shaders/host/clod_scene.hlsli; C++ layouts in CLodSceneLayouts.h).
	namespace Scene {
		// One drawn instance per row (ClodDrawRecord, CLodDrawRecord).
		inline constexpr std::string_view DrawRecords = "Builtin::InstanceDrawRecordBuffer";
		// A draw's mesh template, by ClodDrawRecord.meshTemplateIndex (ClodMeshTemplate, CLodMeshTemplate). CLod's geometry
		// store (MeshManager) makes and registers this buffer and MeshRecords until stage 7 splits it from the renderer's.
		inline constexpr std::string_view MeshTemplates = "Builtin::PerMeshInstanceBuffer";
		// A mesh record, by ClodMeshTemplate.perMeshBufferIndex (ClodMeshRecord, CLodMeshRecord).
		inline constexpr std::string_view MeshRecords = "Builtin::PerMeshBuffer";
		// Instance transforms, by ClodDrawRecord.instanceTransformIndex (ClodHostInstanceTransforms).
		inline constexpr std::string_view InstanceTransforms = "Builtin::PerInstanceTransformBuffer";
		// Object transforms, by ClodMeshTemplate.perObjectBufferIndex (ClodHostObjectTransforms, CLodInstanceTransform).
		inline constexpr std::string_view ObjectTransforms = "Builtin::PerObjectBuffer";
		// Normal matrix rows, by ClodInstanceTransform.normalMatrixBufferIndex (ClodHostNormalMatrices).
		inline constexpr std::string_view NormalMatrices = "Builtin::NormalMatrixBuffer";
		// Skinned assembly placements, by ClodDrawRecord.skinnedAssemblyPlacementIndex.
		inline constexpr std::string_view SkinnedAssemblyPlacements = "Builtin::SkinnedAssemblyPlacements";
	} // namespace Scene

	// The host's views and frame (clod.view.v1).
	namespace View {
		// Camera buffer rows (ClodCamera, CLodCamera).
		inline constexpr std::string_view Cameras = "Builtin::CameraBuffer";
		// Culling camera buffer rows (ClodCullingCamera, CLodCullingCamera).
		inline constexpr std::string_view CullingCameras = "Builtin::CullingCameraBuffer";
		// The frame's constants (ClodFrameConstants, CLodFrameConstants).
		inline constexpr std::string_view FrameConstants = "Builtin::PerFrameBuffer";
		// Per-view targets CLod still imports by name: the primary view's visibility buffer (ray traced primary visibility
		// writes it) and its linear depth (the shadow map's page marking reads it). Stage 4 moves both to CLodViewInput,
		// like the other views' targets.
		inline constexpr std::string_view PrimaryVisibility = "Builtin::PrimaryCamera::VisibilityTexture";
		inline constexpr std::string_view PrimaryLinearDepth = "Builtin::PrimaryCamera::LinearDepthMap";
	} // namespace View

	// Skinning and wind (clod.deformation.v1, optional).
	namespace Deformation {
		inline constexpr std::string_view BoneTransforms = "Builtin::SkeletonResources::BoneTransforms";
		inline constexpr std::string_view InverseSkinMatrices = "Builtin::SkeletonResources::InverseSkinMatrices";
		inline constexpr std::string_view SkinningInstanceInfo = "Builtin::SkeletonResources::SkinningInstanceInfo";
		// Not in the generated Builtin table: procedural wind's BasicRenderer bindings (BrWindBindings.h) bind its membership
		// buffer to this name. Becomes a provider hook in stage 5.
		inline constexpr std::string_view WindSkeletonMembership = "Builtin::DynamicWind::VisibleSkeletonMembership";
	} // namespace Deformation

	// Material data CLod's shaders read through the host's material code (clod.material.v1). Interface-owned: in stage 5
	// the host's material implementation declares these and CLod stops naming them.
	namespace Material {
		inline constexpr std::string_view MaterialData = "Builtin::PerMaterialDataBuffer";
		// Not in the generated Builtin table: the material evaluation buffer was always named by this literal.
		inline constexpr std::string_view EvalData = "Builtin::PerMaterialEvalDataBuffer";
		inline constexpr std::string_view OpenPBRData = "Builtin::PerMaterialOpenPBRDataBuffer";
		inline constexpr std::string_view TextureStreamingFeedback = "Builtin::Material::TextureStreamingFeedbackBuffer";
		inline constexpr std::string_view TextureStreamingMetadata = "Builtin::Material::TextureStreamingMetadataBuffer";

		// The terrain material and its runtime virtual texture, which Reyes displacement samples.
		namespace Terrain {
			inline constexpr std::string_view LayerRefs = "Builtin::Terrain::LayerRefs";
			inline constexpr std::string_view Layers = "Builtin::Terrain::Layers";
			inline constexpr std::string_view Regions = "Builtin::Terrain::Regions";
			inline constexpr std::string_view RvtAlbedoAtlas = "Builtin::Terrain::RvtAlbedoAtlas";
			inline constexpr std::string_view RvtClipInfos = "Builtin::Terrain::RvtClipInfos";
			inline constexpr std::string_view RvtCounters = "Builtin::Terrain::RvtCounters";
			inline constexpr std::string_view RvtHeightAtlas = "Builtin::Terrain::RvtHeightAtlas";
			inline constexpr std::string_view RvtHeightResidentCache = "Builtin::Terrain::RvtHeightResidentCache";
			inline constexpr std::string_view RvtInfo = "Builtin::Terrain::RvtInfo";
			inline constexpr std::string_view RvtMaterialAtlas = "Builtin::Terrain::RvtMaterialAtlas";
			inline constexpr std::string_view RvtNormalAtlas = "Builtin::Terrain::RvtNormalAtlas";
			inline constexpr std::string_view RvtPageKeys = "Builtin::Terrain::RvtPageKeys";
			inline constexpr std::string_view RvtPageTable = "Builtin::Terrain::RvtPageTable";
			inline constexpr std::string_view RvtPhysicalPageAtlas = "Builtin::Terrain::RvtPhysicalPageAtlas";
			inline constexpr std::string_view RvtPhysicalPageOwner = "Builtin::Terrain::RvtPhysicalPageOwner";
			inline constexpr std::string_view RvtRequestList = "Builtin::Terrain::RvtRequestList";
			inline constexpr std::string_view RvtRequestMasks = "Builtin::Terrain::RvtRequestMasks";
			inline constexpr std::string_view RvtStats = "Builtin::Terrain::RvtStats";
			inline constexpr std::string_view Sets = "Builtin::Terrain::Sets";
			inline constexpr std::string_view StochasticLayers = "Builtin::Terrain::StochasticLayers";
			inline constexpr std::string_view WeightBlocks = "Builtin::Terrain::WeightBlocks";
		} // namespace Terrain
	} // namespace Material

	// What shading transparent samples needs: lights, environment, the OpenPBR tables and blue noise
	// (clod.transparent-shading.v1). Interface-owned: replaced by the host callback ClodHostShadeTransparent in stage 5,
	// after which CLod keeps no light loop and names none of these.
	namespace TransparentShading {
		namespace Light {
			inline constexpr std::string_view ActiveLightIndices = "Builtin::Light::ActiveLightIndices";
			inline constexpr std::string_view BufferGroup = "Builtin::Light::BufferGroup";
			inline constexpr std::string_view DirectionalLightCascadeBuffer = "Builtin::Light::DirectionalLightCascadeBuffer";
			inline constexpr std::string_view GridCells = "Builtin::Light::GridCells";
			inline constexpr std::string_view GridIndices = "Builtin::Light::GridIndices";
			inline constexpr std::string_view InfoBuffer = "Builtin::Light::InfoBuffer";
		} // namespace Light

		namespace Environment {
			inline constexpr std::string_view InfoBuffer = "Builtin::Environment::InfoBuffer";
			inline constexpr std::string_view PrefilteredCubemapsGroup = "Builtin::Environment::PrefilteredCubemapsGroup";
		} // namespace Environment

		namespace OpenPBR {
			inline constexpr std::string_view FuzzLTC = "Builtin::OpenPBR::FuzzLTC";
			inline constexpr std::string_view IdealMetalAverageEnergyComplement = "Builtin::OpenPBR::IdealMetalAverageEnergyComplement";
			inline constexpr std::string_view IdealMetalEnergyComplement = "Builtin::OpenPBR::IdealMetalEnergyComplement";
			inline constexpr std::string_view OpaqueDielectricAverageEnergyComplement = "Builtin::OpenPBR::OpaqueDielectricAverageEnergyComplement";
			inline constexpr std::string_view OpaqueDielectricEnergyComplement = "Builtin::OpenPBR::OpaqueDielectricEnergyComplement";
		} // namespace OpenPBR

		namespace Noise {
			inline constexpr std::string_view BlueNoise2D = "Builtin::Noise::BlueNoise2D";
		} // namespace Noise
	} // namespace TransparentShading

	// Host targets CLod writes (clod.outputs.v1, all optional).
	namespace Outputs {
		// The HDR color the transparent resolve composites into.
		inline constexpr std::string_view HDRColor = "Builtin::Color::HDRColorTarget";
		// The primary view's projected depth and the canonical surface's device depth, which the per-view linear depth copy
		// writes.
		inline constexpr std::string_view ProjectedDepth = "Builtin::PrimaryCamera::ProjectedDepthTexture";
		inline constexpr std::string_view DeviceDepth = "sarp.surface.device-depth";
		// The debug visualization target.
		inline constexpr std::string_view DebugVisualization = "Builtin::DebugVisualization";
	} // namespace Outputs
} // namespace CLodIn
