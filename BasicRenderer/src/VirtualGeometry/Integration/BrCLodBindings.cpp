#include "VirtualGeometry/Integration/BrCLodBindings.h"

#include <string>

#include "BuiltinResources.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"

namespace br::render {

	namespace {
		// Every CLod resource name with the renderer's graph name for it: X(constant, host name). The constant's qualified name is
		// its logical name. Three names have no generated Builtin entry and were always literals in the renderer: they are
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
	X(CLodIn::CameraBuffer, Builtin::CameraBuffer) \
	X(CLodIn::CullingCameraBuffer, Builtin::CullingCameraBuffer) \
	X(CLodIn::DebugVisualization, Builtin::DebugVisualization) \
	X(CLodIn::InstanceDrawRecordBuffer, Builtin::InstanceDrawRecordBuffer) \
	X(CLodIn::NormalMatrixBuffer, Builtin::NormalMatrixBuffer) \
	X(CLodIn::PerFrameBuffer, Builtin::PerFrameBuffer) \
	X(CLodIn::PerInstanceTransformBuffer, Builtin::PerInstanceTransformBuffer) \
	X(CLodIn::PerMaterialDataBuffer, Builtin::PerMaterialDataBuffer) \
	X(CLodIn::PerMaterialEvalDataBuffer, std::string_view{ "Builtin::PerMaterialEvalDataBuffer" }) \
	X(CLodIn::PerMaterialOpenPBRDataBuffer, Builtin::PerMaterialOpenPBRDataBuffer) \
	X(CLodIn::PerMeshBuffer, Builtin::PerMeshBuffer) \
	X(CLodIn::PerMeshInstanceBuffer, Builtin::PerMeshInstanceBuffer) \
	X(CLodIn::PerObjectBuffer, Builtin::PerObjectBuffer) \
	X(CLodIn::SkinnedAssemblyPlacements, Builtin::SkinnedAssemblyPlacements) \
	X(CLodIn::Color::HDRColorTarget, Builtin::Color::HDRColorTarget) \
	X(CLodIn::DynamicWind::VisibleSkeletonMembership, std::string_view{ "Builtin::DynamicWind::VisibleSkeletonMembership" }) \
	X(CLodIn::Environment::InfoBuffer, Builtin::Environment::InfoBuffer) \
	X(CLodIn::Environment::PrefilteredCubemapsGroup, Builtin::Environment::PrefilteredCubemapsGroup) \
	X(CLodIn::IndirectCommandBuffers::Master, Builtin::IndirectCommandBuffers::Master) \
	X(CLodIn::Light::ActiveLightIndices, Builtin::Light::ActiveLightIndices) \
	X(CLodIn::Light::BufferGroup, Builtin::Light::BufferGroup) \
	X(CLodIn::Light::DirectionalLightCascadeBuffer, Builtin::Light::DirectionalLightCascadeBuffer) \
	X(CLodIn::Light::GridCells, Builtin::Light::GridCells) \
	X(CLodIn::Light::GridIndices, Builtin::Light::GridIndices) \
	X(CLodIn::Light::InfoBuffer, Builtin::Light::InfoBuffer) \
	X(CLodIn::Material::TextureStreamingFeedbackBuffer, Builtin::Material::TextureStreamingFeedbackBuffer) \
	X(CLodIn::Material::TextureStreamingMetadataBuffer, Builtin::Material::TextureStreamingMetadataBuffer) \
	X(CLodIn::Noise::BlueNoise2D, Builtin::Noise::BlueNoise2D) \
	X(CLodIn::OpenPBR::FuzzLTC, Builtin::OpenPBR::FuzzLTC) \
	X(CLodIn::OpenPBR::IdealMetalAverageEnergyComplement, Builtin::OpenPBR::IdealMetalAverageEnergyComplement) \
	X(CLodIn::OpenPBR::IdealMetalEnergyComplement, Builtin::OpenPBR::IdealMetalEnergyComplement) \
	X(CLodIn::OpenPBR::OpaqueDielectricAverageEnergyComplement, Builtin::OpenPBR::OpaqueDielectricAverageEnergyComplement) \
	X(CLodIn::OpenPBR::OpaqueDielectricEnergyComplement, Builtin::OpenPBR::OpaqueDielectricEnergyComplement) \
	X(CLodIn::PrimaryCamera::DepthTexture, Builtin::PrimaryCamera::DepthTexture) \
	X(CLodIn::PrimaryCamera::LinearDepthMap, Builtin::PrimaryCamera::LinearDepthMap) \
	X(CLodIn::PrimaryCamera::ProjectedDepthTexture, Builtin::PrimaryCamera::ProjectedDepthTexture) \
	X(CLodIn::PrimaryCamera::VisibilityTexture, Builtin::PrimaryCamera::VisibilityTexture) \
	X(CLodIn::RayTracing::SunShadow, Builtin::RayTracing::SunShadow) \
	X(CLodIn::SkeletonResources::BoneTransforms, Builtin::SkeletonResources::BoneTransforms) \
	X(CLodIn::SkeletonResources::InverseBindMatrices, Builtin::SkeletonResources::InverseBindMatrices) \
	X(CLodIn::SkeletonResources::InverseSkinMatrices, Builtin::SkeletonResources::InverseSkinMatrices) \
	X(CLodIn::SkeletonResources::SkinningInstanceInfo, Builtin::SkeletonResources::SkinningInstanceInfo) \
	X(CLodIn::Surface::BaseColorOpacity, Builtin::Surface::BaseColorOpacity) \
	X(CLodIn::Surface::DeviceDepth, Builtin::Surface::DeviceDepth) \
	X(CLodIn::Surface::Emissive, Builtin::Surface::Emissive) \
	X(CLodIn::Surface::Identity, Builtin::Surface::Identity) \
	X(CLodIn::Surface::Motion, Builtin::Surface::Motion) \
	X(CLodIn::Surface::NormalRoughness, Builtin::Surface::NormalRoughness) \
	X(CLodIn::Surface::Payload0, Builtin::Surface::Payload0) \
	X(CLodIn::Surface::Payload1, Builtin::Surface::Payload1) \
	X(CLodIn::Surface::SpecularAo, Builtin::Surface::SpecularAo) \
	X(CLodIn::Terrain::LayerRefs, Builtin::Terrain::LayerRefs) \
	X(CLodIn::Terrain::Layers, Builtin::Terrain::Layers) \
	X(CLodIn::Terrain::Regions, Builtin::Terrain::Regions) \
	X(CLodIn::Terrain::RvtAlbedoAtlas, Builtin::Terrain::RvtAlbedoAtlas) \
	X(CLodIn::Terrain::RvtClipInfos, Builtin::Terrain::RvtClipInfos) \
	X(CLodIn::Terrain::RvtCounters, Builtin::Terrain::RvtCounters) \
	X(CLodIn::Terrain::RvtHeightAtlas, Builtin::Terrain::RvtHeightAtlas) \
	X(CLodIn::Terrain::RvtHeightResidentCache, Builtin::Terrain::RvtHeightResidentCache) \
	X(CLodIn::Terrain::RvtInfo, Builtin::Terrain::RvtInfo) \
	X(CLodIn::Terrain::RvtMaterialAtlas, Builtin::Terrain::RvtMaterialAtlas) \
	X(CLodIn::Terrain::RvtNormalAtlas, Builtin::Terrain::RvtNormalAtlas) \
	X(CLodIn::Terrain::RvtPageKeys, Builtin::Terrain::RvtPageKeys) \
	X(CLodIn::Terrain::RvtPageTable, Builtin::Terrain::RvtPageTable) \
	X(CLodIn::Terrain::RvtPhysicalPageAtlas, Builtin::Terrain::RvtPhysicalPageAtlas) \
	X(CLodIn::Terrain::RvtPhysicalPageOwner, Builtin::Terrain::RvtPhysicalPageOwner) \
	X(CLodIn::Terrain::RvtRequestList, Builtin::Terrain::RvtRequestList) \
	X(CLodIn::Terrain::RvtRequestMasks, Builtin::Terrain::RvtRequestMasks) \
	X(CLodIn::Terrain::RvtStats, Builtin::Terrain::RvtStats) \
	X(CLodIn::Terrain::Sets, Builtin::Terrain::Sets) \
	X(CLodIn::Terrain::StochasticLayers, Builtin::Terrain::StochasticLayers) \
	X(CLodIn::Terrain::WeightBlocks, Builtin::Terrain::WeightBlocks)

		// Exactness guard for stage 3a: every constant still holds the renderer's exact name, so no resource string changes.
		// Stage 3b drops these asserts when it flips the constants to their logical names.
#define BR_CLOD_CHECK_HOST_NAME(constant, host) static_assert((constant) == (host), #constant " is not the renderer's name for it");
		BR_CLOD_RESOURCE_NAMES(BR_CLOD_CHECK_HOST_NAME)
#undef BR_CLOD_CHECK_HOST_NAME
	} // namespace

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
