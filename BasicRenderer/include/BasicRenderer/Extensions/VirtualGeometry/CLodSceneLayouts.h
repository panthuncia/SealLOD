#pragma once

#include <cstddef>

#include "BasicRenderer/Extensions/ShaderBuffers.h"

// The host scene rows CLod's shaders read, under CLod's names. They are the C++ side of the types the host scene shader
// interface declares (shaders/host/clod_scene.hlsli): BasicRenderer's own GPU structs behind aliases, so CLod code that
// uploads or reads these rows can name CLod types while the layouts stay BasicRenderer's (no copies). The sizes are the
// structured buffer strides the HLSL declarations give.
namespace clod {

	// One drawn instance: its mesh template, instance transform, CLod offsets row, skinned placement and skinning type.
	// HLSL: ClodDrawRecord (BasicRenderer: InstanceDrawRecordBuffer).
	using CLodDrawRecord = ::InstanceDrawRecordCB;
	// A mesh template: its mesh record, bounds, CLod identity checks and material palette range.
	// HLSL: ClodMeshTemplate (PerMeshInstanceBuffer).
	using CLodMeshTemplate = ::PerMeshInstanceCB;
	// A mesh record: its material bindings, vertex layout, bounds and CLod buffer offsets.
	// HLSL: ClodMeshRecord (PerMeshBuffer).
	using CLodMeshRecord = ::PerMeshCB;
	// An instance transform row: model, previous model and inverse model matrices, normal matrix row, object flags and
	// stable scene id. HLSL: ClodInstanceTransform (PerObjectBuffer).
	using CLodInstanceTransform = ::PerObjectCB;
	// A row of the host's camera buffer. HLSL: ClodCamera (Camera).
	using CLodCamera = ::CameraInfo;
	// A row of the host's culling camera buffer. HLSL: ClodCullingCamera (CullingCameraInfo).
	using CLodCullingCamera = ::CullingCameraInfo;
	// The host's per-frame constants. HLSL: ClodFrameConstants (PerFrameBuffer).
	using CLodFrameConstants = ::PerFrameCB;
	// A bounding sphere (centre xyz, radius w). HLSL: ClodBoundingSphere (BoundingSphere).
	using CLodBoundingSphere = ::BoundingSphere;

	static_assert(sizeof(CLodDrawRecord) == 28u, "CLodDrawRecord must match HLSL InstanceDrawRecordBuffer stride.");
	static_assert(sizeof(CLodMeshTemplate) == 52u, "CLodMeshTemplate must match HLSL PerMeshInstanceBuffer stride.");
	static_assert(sizeof(CLodMeshRecord) == 72u, "CLodMeshRecord must match HLSL PerMeshBuffer stride.");
	static_assert(sizeof(CLodInstanceTransform) == 208u, "CLodInstanceTransform must match HLSL PerObjectBuffer stride.");
	static_assert(sizeof(CLodCamera) == 736u, "CLodCamera must match HLSL Camera stride.");
	static_assert(sizeof(CLodCullingCamera) == 320u, "CLodCullingCamera must match HLSL CullingCameraInfo stride.");
	static_assert(sizeof(CLodFrameConstants) == 240u, "CLodFrameConstants must match HLSL PerFrameBuffer.");
	static_assert(sizeof(CLodBoundingSphere) == 16u, "CLodBoundingSphere must match HLSL BoundingSphere.");

	// The fields CLod's shaders index by.
	static_assert(offsetof(CLodDrawRecord, meshTemplateIndex) == 0u);
	static_assert(offsetof(CLodDrawRecord, instanceTransformIndex) == 4u);
	static_assert(offsetof(CLodDrawRecord, clodOffsetIndex) == 8u);
	static_assert(offsetof(CLodDrawRecord, skinnedAssemblyPlacementIndex) == 12u);
	static_assert(offsetof(CLodDrawRecord, skinningTypeSlot) == 16u);
	static_assert(offsetof(CLodMeshTemplate, perMeshBufferIndex) == 0u);
	static_assert(offsetof(CLodMeshTemplate, boundingSphere) == 16u);
	static_assert(offsetof(CLodMeshTemplate, materialPaletteBase) == 44u);
	static_assert(offsetof(CLodMeshRecord, boundingSphere) == 28u);
	static_assert(offsetof(CLodMeshRecord, clodMeshletBufferOffset) == 44u);
	static_assert(offsetof(CLodInstanceTransform, prevModelMatrix) == 64u);
	static_assert(offsetof(CLodInstanceTransform, normalMatrixBufferIndex) == 192u);
	static_assert(offsetof(CLodInstanceTransform, objectFlags) == 196u);
	static_assert(offsetof(CLodCullingCamera, viewProjection) == 112u);
	static_assert(offsetof(CLodCullingCamera, projectionInverse) == 256u);

} // namespace clod
