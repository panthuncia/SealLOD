#ifndef BR_HAIR_HOST_COMMON_HLSLI
#define BR_HAIR_HOST_COMMON_HLSLI

// What BasicRenderer's implementations of the hair shader interfaces share: the renderer's structs next to the module
// shader ABI, and the renderer's Camera from the contract's OrgCamera.
//
// The hair shaders include ORGModuleServices' orgModuleAbi.hlsli, which declares the root constants, descriptor-index table
// and samplers exactly as the renderer's cbuffers.hlsli does; cbuffers.hlsli, which the renderer's headers below include,
// skips its own when ORG_MODULE_ABI_ROOT_DECLARED is set.

#include "ORGModuleServices/Modules/orgModuleAbi.hlsli"
#include "ORGModuleServices/Modules/orgSceneContracts.hlsli"
#include "include/structs.hlsli"

// The renderer's camera holding the contract camera's values: the two have the same layout and fields.
Camera BrHairCamera(OrgCamera source)
{
    Camera camera;
    camera.positionWorldSpace = source.positionWorldSpace;
    camera.view = source.view;
    camera.viewInverse = source.viewInverse;
    camera.projection = source.projection;
    camera.projectionInverse = source.projectionInverse;
    camera.viewProjection = source.viewProjection;
    camera.prevView = source.prevView;
    camera.prevJitteredProjection = source.prevJitteredProjection;
    camera.prevUnjitteredProjection = source.prevUnjitteredProjection;
    camera.unjitteredProjection = source.unjitteredProjection;
    camera.clippingPlanes[0].plane = source.clippingPlanes[0].plane;
    camera.clippingPlanes[1].plane = source.clippingPlanes[1].plane;
    camera.clippingPlanes[2].plane = source.clippingPlanes[2].plane;
    camera.clippingPlanes[3].plane = source.clippingPlanes[3].plane;
    camera.clippingPlanes[4].plane = source.clippingPlanes[4].plane;
    camera.clippingPlanes[5].plane = source.clippingPlanes[5].plane;
    camera.fov = source.fov;
    camera.aspectRatio = source.aspectRatio;
    camera.zNear = source.zNear;
    camera.zFar = source.zFar;
    camera.depthBufferArrayIndex = source.depthBufferArrayIndex;
    camera.depthResX = source.depthResX;
    camera.depthResY = source.depthResY;
    camera.numDepthMips = source.numDepthMips;
    camera.isOrtho = source.isOrtho;
    camera.UVScaleToNextPowerOf2 = source.UVScaleToNextPowerOf2;
    camera.lodResY = source.lodResY;
    return camera;
}

#endif // BR_HAIR_HOST_COMMON_HLSLI
