#pragma once

#include <string_view>

// The graph resource names the CLod runtime uses, in one place. CLod's C++ names resources only through these constants.
//
// - CLod, CLodVsm and CLodRt are the resources CLod owns (it makes and registers them): the geometry tables and streaming
//   state, the directional virtual shadow map's, and the ray tracing scene's.
// - CLodIn are the host resources CLod imports, in one nested namespace per contract (Scene, View, Deformation, Outputs).
//   Their values are the host's names. Material data is not here: CLod's passes declare it through the host's implementations
//   of CLod's material shader interfaces (CLodShaderInterfaces.h), never by name. Neither is what shading transparent
//   samples reads: CLod's transparent passes declare it through the host's implementation of the transparency module's
//   oit.shading.v1 (BasicRenderer/Extensions/Transparency/OitShaderInterfaces.h).
//
// CLod, CLodVsm and CLodRt hold logical names ("CLod::Groups"), the same names CLod's shaders use for their slots; the host's
// bindings (MakeBrCLodBindings) map them to its own, and ORG lets a declared slot answer to either name of a binding
// (RenderGraph::ShaderSlotAliases), so host shaders that include CLod headers and CLod passes that run host shader text both
// bind. CLodIn values are still the host's names: the host data they name is read only inside the host's implementations of
// CLod's shader interfaces. The logical name of a constant is its qualified C++ name.

namespace CLod {
	inline constexpr std::string_view Offsets = "CLod::Offsets";
	inline constexpr std::string_view Groups = "CLod::Groups";
	inline constexpr std::string_view GroupChunks = "CLod::GroupChunks";
	inline constexpr std::string_view GroupPageMap = "CLod::GroupPageMap";
	inline constexpr std::string_view Segments = "CLod::Segments";
	inline constexpr std::string_view MeshMetadata = "CLod::MeshMetadata";
	inline constexpr std::string_view Nodes = "CLod::Nodes";
	inline constexpr std::string_view NodeSkinningInfos = "CLod::NodeSkinningInfos";
	inline constexpr std::string_view NodeBoneIndices = "CLod::NodeBoneIndices";
	inline constexpr std::string_view AssemblyTransforms = "CLod::AssemblyTransforms";
	inline constexpr std::string_view AssemblyInstances = "CLod::AssemblyInstances";
	inline constexpr std::string_view AssemblyMaterialBases = "CLod::AssemblyMaterialBases";
	inline constexpr std::string_view AssemblyBoneRemaps = "CLod::AssemblyBoneRemaps";
	inline constexpr std::string_view AssemblyBoneRemapIndices = "CLod::AssemblyBoneRemapIndices";
	inline constexpr std::string_view PageTable = "CLod::PageTable";
	inline constexpr std::string_view LevelInfos = "CLod::LevelInfos";
	inline constexpr std::string_view StreamingLoadCounter = "CLod::StreamingLoadCounter";
	inline constexpr std::string_view StreamingLoadRequestKeys = "CLod::StreamingLoadRequestKeys";
	inline constexpr std::string_view StreamingLoadRequests = "CLod::StreamingLoadRequests";
	inline constexpr std::string_view StreamingTouchedGroups = "CLod::StreamingTouchedGroups";
	inline constexpr std::string_view StreamingTouchedGroupsBits = "CLod::StreamingTouchedGroupsBits";
	inline constexpr std::string_view StreamingTouchedGroupsCounter = "CLod::StreamingTouchedGroupsCounter";
	inline constexpr std::string_view StreamingNonResidentBits = "CLod::StreamingNonResidentBits";
	inline constexpr std::string_view StreamingRuntimeState = "CLod::StreamingRuntimeState";
} // namespace CLod

// The directional virtual shadow map's resources (the host names them Builtin::Shadows::CLod*).
namespace CLodVsm {
	inline constexpr std::string_view ClipmapInfo = "CLodVsm::ClipmapInfo";
	inline constexpr std::string_view PhysicalPages = "CLodVsm::PhysicalPages";
	inline constexpr std::string_view PageTable = "CLodVsm::PageTable";
	inline constexpr std::string_view PageMetadata = "CLodVsm::PageMetadata";
	inline constexpr std::string_view Stats = "CLodVsm::Stats";
	inline constexpr std::string_view DirectionalPageViewInfo = "CLodVsm::DirectionalPageViewInfo";
	inline constexpr std::string_view CompactMainCamera = "CLodVsm::CompactMainCamera";
	inline constexpr std::string_view CompactShadowCameras = "CLodVsm::CompactShadowCameras";
} // namespace CLodVsm

// The ray tracing scene's resources.
namespace CLodRt {
	inline constexpr std::string_view BlasCache = "CLodRt::BlasCache";
	inline constexpr std::string_view BlasData = "CLodRt::BlasData";
	inline constexpr std::string_view ClasInfo = "CLodRt::ClasInfo";
	inline constexpr std::string_view ClasPool = "CLodRt::ClasPool";
	inline constexpr std::string_view InstanceRows = "CLodRt::InstanceRows";
	inline constexpr std::string_view MicromapArrays = "CLodRt::MicromapArrays";
	inline constexpr std::string_view Tlas = "CLodRt::Tlas";
} // namespace CLodRt

// The host resources CLod imports, grouped by the contract each belongs to. MakeCLodManifest lists, per CLod extension, the
// ones its passes use; Scene and View are what every host must give CLod, the rest is optional or interface-owned.
namespace CLodIn {
	// The host scene CLod draws (clod.scene.v1): the rows behind the host scene shader interface's tables
	// (shaders/host/clod_scene.hlsli; C++ layouts in CLodSceneLayouts.h).
	namespace Scene {
		// One drawn instance per row (ClodDrawRecord, CLodDrawRecord).
		inline constexpr std::string_view DrawRecords = "Builtin::InstanceDrawRecordBuffer";
		// A draw's mesh template, by ClodDrawRecord.meshTemplateIndex (ClodMeshTemplate, CLodMeshTemplate). The host (BR's
		// MeshManager) makes and registers this buffer and MeshRecords; CLod's geometry store owns only CLod's tables.
		inline constexpr std::string_view MeshTemplates = "Builtin::PerMeshInstanceBuffer";
		// Host material records, by material slot (ClodMeshTemplate.materialSlotBase onward): CLod passes declare them for
		// the host material interface (host/clod_material.hlsli), which reads them; CLod itself does not.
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
