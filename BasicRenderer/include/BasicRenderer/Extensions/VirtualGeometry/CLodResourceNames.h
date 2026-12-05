#pragma once

#include <string_view>

// The graph resource names the CLod runtime uses, in one place. CLod's C++ names resources only through these constants.
//
// - CLod, CLodVsm and CLodRt are the resources CLod owns (it makes and registers them): the geometry tables and streaming
//   state, the directional virtual shadow map's, and the ray tracing scene's.
// - CLodIn are the host resources CLod imports. Their nested namespaces mirror the host's names.
//
// Today (C7 stage 3a) every value is still the host's exact name, so nothing a pass declares, registers or binds changes.
// Stage 3b flips the values to logical names ("CLod::Groups", "CLodIn::Terrain::RvtInfo") together with the HLSL slot names,
// and the host's bindings (MakeBrCLodBindings) map them back. The logical name of a constant is its qualified C++ name.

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

// The host resources CLod imports.
namespace CLodIn {
	inline constexpr std::string_view CameraBuffer = "Builtin::CameraBuffer";
	inline constexpr std::string_view CullingCameraBuffer = "Builtin::CullingCameraBuffer";
	inline constexpr std::string_view DebugVisualization = "Builtin::DebugVisualization";
	inline constexpr std::string_view InstanceDrawRecordBuffer = "Builtin::InstanceDrawRecordBuffer";
	inline constexpr std::string_view NormalMatrixBuffer = "Builtin::NormalMatrixBuffer";
	inline constexpr std::string_view PerFrameBuffer = "Builtin::PerFrameBuffer";
	inline constexpr std::string_view PerInstanceTransformBuffer = "Builtin::PerInstanceTransformBuffer";
	inline constexpr std::string_view PerMaterialDataBuffer = "Builtin::PerMaterialDataBuffer";
	// Not in the generated Builtin table: the material evaluation buffer was always named by this literal.
	inline constexpr std::string_view PerMaterialEvalDataBuffer = "Builtin::PerMaterialEvalDataBuffer";
	inline constexpr std::string_view PerMaterialOpenPBRDataBuffer = "Builtin::PerMaterialOpenPBRDataBuffer";
	inline constexpr std::string_view PerMeshBuffer = "Builtin::PerMeshBuffer";
	inline constexpr std::string_view PerMeshInstanceBuffer = "Builtin::PerMeshInstanceBuffer";
	inline constexpr std::string_view PerObjectBuffer = "Builtin::PerObjectBuffer";
	inline constexpr std::string_view SkinnedAssemblyPlacements = "Builtin::SkinnedAssemblyPlacements";

	namespace Color {
		inline constexpr std::string_view HDRColorTarget = "Builtin::Color::HDRColorTarget";
	} // namespace Color

	namespace DynamicWind {
		// Not in the generated Builtin table: procedural wind's BasicRenderer bindings (BrWindBindings.h) bind its membership
		// buffer to this name.
		inline constexpr std::string_view VisibleSkeletonMembership = "Builtin::DynamicWind::VisibleSkeletonMembership";
	} // namespace DynamicWind

	namespace Environment {
		inline constexpr std::string_view InfoBuffer = "Builtin::Environment::InfoBuffer";
		inline constexpr std::string_view PrefilteredCubemapsGroup = "Builtin::Environment::PrefilteredCubemapsGroup";
	} // namespace Environment

	namespace IndirectCommandBuffers {
		inline constexpr std::string_view Master = "Builtin::IndirectCommandBuffers::Master";
	} // namespace IndirectCommandBuffers

	namespace Light {
		inline constexpr std::string_view ActiveLightIndices = "Builtin::Light::ActiveLightIndices";
		inline constexpr std::string_view BufferGroup = "Builtin::Light::BufferGroup";
		inline constexpr std::string_view DirectionalLightCascadeBuffer = "Builtin::Light::DirectionalLightCascadeBuffer";
		inline constexpr std::string_view GridCells = "Builtin::Light::GridCells";
		inline constexpr std::string_view GridIndices = "Builtin::Light::GridIndices";
		inline constexpr std::string_view InfoBuffer = "Builtin::Light::InfoBuffer";
	} // namespace Light

	namespace Material {
		inline constexpr std::string_view TextureStreamingFeedbackBuffer = "Builtin::Material::TextureStreamingFeedbackBuffer";
		inline constexpr std::string_view TextureStreamingMetadataBuffer = "Builtin::Material::TextureStreamingMetadataBuffer";
	} // namespace Material

	namespace Noise {
		inline constexpr std::string_view BlueNoise2D = "Builtin::Noise::BlueNoise2D";
	} // namespace Noise

	namespace OpenPBR {
		inline constexpr std::string_view FuzzLTC = "Builtin::OpenPBR::FuzzLTC";
		inline constexpr std::string_view IdealMetalAverageEnergyComplement = "Builtin::OpenPBR::IdealMetalAverageEnergyComplement";
		inline constexpr std::string_view IdealMetalEnergyComplement = "Builtin::OpenPBR::IdealMetalEnergyComplement";
		inline constexpr std::string_view OpaqueDielectricAverageEnergyComplement = "Builtin::OpenPBR::OpaqueDielectricAverageEnergyComplement";
		inline constexpr std::string_view OpaqueDielectricEnergyComplement = "Builtin::OpenPBR::OpaqueDielectricEnergyComplement";
	} // namespace OpenPBR

	namespace PrimaryCamera {
		inline constexpr std::string_view DepthTexture = "Builtin::PrimaryCamera::DepthTexture";
		inline constexpr std::string_view LinearDepthMap = "Builtin::PrimaryCamera::LinearDepthMap";
		inline constexpr std::string_view ProjectedDepthTexture = "Builtin::PrimaryCamera::ProjectedDepthTexture";
		inline constexpr std::string_view VisibilityTexture = "Builtin::PrimaryCamera::VisibilityTexture";
	} // namespace PrimaryCamera

	namespace RayTracing {
		inline constexpr std::string_view SunShadow = "Builtin::RayTracing::SunShadow";
	} // namespace RayTracing

	namespace SkeletonResources {
		inline constexpr std::string_view BoneTransforms = "Builtin::SkeletonResources::BoneTransforms";
		inline constexpr std::string_view InverseBindMatrices = "Builtin::SkeletonResources::InverseBindMatrices";
		inline constexpr std::string_view InverseSkinMatrices = "Builtin::SkeletonResources::InverseSkinMatrices";
		inline constexpr std::string_view SkinningInstanceInfo = "Builtin::SkeletonResources::SkinningInstanceInfo";
	} // namespace SkeletonResources

	namespace Surface {
		inline constexpr std::string_view BaseColorOpacity = "sarp.surface.base-color-opacity";
		inline constexpr std::string_view DeviceDepth = "sarp.surface.device-depth";
		inline constexpr std::string_view Emissive = "sarp.surface.emissive";
		inline constexpr std::string_view Identity = "sarp.surface.identity";
		inline constexpr std::string_view Motion = "sarp.surface.motion";
		inline constexpr std::string_view NormalRoughness = "sarp.surface.normal-roughness";
		inline constexpr std::string_view Payload0 = "sarp.surface.payload0";
		inline constexpr std::string_view Payload1 = "sarp.surface.payload1";
		inline constexpr std::string_view SpecularAo = "sarp.surface.specular-ao";
	} // namespace Surface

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
} // namespace CLodIn
