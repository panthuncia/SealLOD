#ifndef HOST_CLOD_SCENE_HLSLI
#define HOST_CLOD_SCENE_HLSLI

// The CLod host scene interface (clod.scene.v1): what CLod's shaders read from the host's scene. CLod includes it from its
// scene layer (CLodShaders/include/clodScene.hlsli) after its scene types (CLodShaders/include/clodSceneTypes.hlsli), and
// reaches everything else about the scene (mesh templates, frame constants, culling views, assembly transforms) through
// that layer. BasicRenderer's implementation is include/clodHostScene.hlsli.
//
// Cameras are the host's: one row per view, in the layout of OMS OrgCamera (View::Cameras).
//   ClodCamera                                             the host's camera row type
//   StructuredBuffer<ClodCamera> ClodHostCameras()         views by camera buffer index
//
// Draws and instances return CLod's structs, filled from whatever the host stores:
//   ClodDrawRecord ClodHostLoadDrawRecord(uint drawRecordIndex)
//   ClodInstanceTransform ClodHostLoadInstanceTransform(uint instanceTransformIndex)
//   ClodBoundingSphere ClodHostLoadCoarseCullBounds(uint drawRecordIndex, ClodMeshTemplate meshTemplate, out float boundsScale)
//       the sphere coarse (instance) culling tests, in object space, and the scale deformation allows it (at least 1).
//       A host with nothing of its own returns meshTemplate.boundingSphere and max(meshTemplate.deformedBoundsScale, 1).
//
// Validation builds (CLOD_MESH_IDENTITY_VALIDATION) also call:
//   uint2 ClodHostDrawMeshIdentity(uint drawRecordIndex)   the mesh identity (lo, hi) the draw was made for, 0 untagged
//
// The resources an implementation reads are CLod's imports CLodIn::View::Cameras and CLodIn::Scene, which every CLod pass that
// reads the scene declares and the host binds to its own buffers (CLodResourceNames.h). The HLSL may name them either way.
// Functions may be macros.

#include "include/clodHostScene.hlsli"

#endif // HOST_CLOD_SCENE_HLSLI
