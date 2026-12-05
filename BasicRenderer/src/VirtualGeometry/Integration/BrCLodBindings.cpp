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
	X(CLodIn::Material::MaterialData, Builtin::PerMaterialDataBuffer) \
	X(CLodIn::Material::EvalData, std::string_view{ "Builtin::PerMaterialEvalDataBuffer" }) \
	X(CLodIn::Material::OpenPBRData, Builtin::PerMaterialOpenPBRDataBuffer) \
	X(CLodIn::Material::TextureStreamingFeedback, Builtin::Material::TextureStreamingFeedbackBuffer) \
	X(CLodIn::Material::TextureStreamingMetadata, Builtin::Material::TextureStreamingMetadataBuffer) \
	X(CLodIn::Material::Terrain::LayerRefs, Builtin::Terrain::LayerRefs) \
	X(CLodIn::Material::Terrain::Layers, Builtin::Terrain::Layers) \
	X(CLodIn::Material::Terrain::Regions, Builtin::Terrain::Regions) \
	X(CLodIn::Material::Terrain::RvtAlbedoAtlas, Builtin::Terrain::RvtAlbedoAtlas) \
	X(CLodIn::Material::Terrain::RvtClipInfos, Builtin::Terrain::RvtClipInfos) \
	X(CLodIn::Material::Terrain::RvtCounters, Builtin::Terrain::RvtCounters) \
	X(CLodIn::Material::Terrain::RvtHeightAtlas, Builtin::Terrain::RvtHeightAtlas) \
	X(CLodIn::Material::Terrain::RvtHeightResidentCache, Builtin::Terrain::RvtHeightResidentCache) \
	X(CLodIn::Material::Terrain::RvtInfo, Builtin::Terrain::RvtInfo) \
	X(CLodIn::Material::Terrain::RvtMaterialAtlas, Builtin::Terrain::RvtMaterialAtlas) \
	X(CLodIn::Material::Terrain::RvtNormalAtlas, Builtin::Terrain::RvtNormalAtlas) \
	X(CLodIn::Material::Terrain::RvtPageKeys, Builtin::Terrain::RvtPageKeys) \
	X(CLodIn::Material::Terrain::RvtPageTable, Builtin::Terrain::RvtPageTable) \
	X(CLodIn::Material::Terrain::RvtPhysicalPageAtlas, Builtin::Terrain::RvtPhysicalPageAtlas) \
	X(CLodIn::Material::Terrain::RvtPhysicalPageOwner, Builtin::Terrain::RvtPhysicalPageOwner) \
	X(CLodIn::Material::Terrain::RvtRequestList, Builtin::Terrain::RvtRequestList) \
	X(CLodIn::Material::Terrain::RvtRequestMasks, Builtin::Terrain::RvtRequestMasks) \
	X(CLodIn::Material::Terrain::RvtStats, Builtin::Terrain::RvtStats) \
	X(CLodIn::Material::Terrain::Sets, Builtin::Terrain::Sets) \
	X(CLodIn::Material::Terrain::StochasticLayers, Builtin::Terrain::StochasticLayers) \
	X(CLodIn::Material::Terrain::WeightBlocks, Builtin::Terrain::WeightBlocks) \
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
