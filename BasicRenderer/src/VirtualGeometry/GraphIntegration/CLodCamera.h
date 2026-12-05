#pragma once

#include <cstddef>
#include <cstring>

#include <ORGModuleServices/Modules/SceneContracts.h>

#include "BasicRenderer/Extensions/ShaderBuffers.h"

// CLod's passes still work on BasicRenderer's CameraInfo and XMMATRIX: the contract's camera (CLodViewInput::camera) converts to it
// by copying bytes, which these checks keep valid.
namespace br::render {

    // CLodViewInput carries the camera in the contract's layout, which is CameraInfo's field for field, so the two convert
    // by copying bytes.
    static_assert(sizeof(CameraInfo) == sizeof(org::modules::scene::Camera));
    static_assert(alignof(CameraInfo) == alignof(org::modules::scene::Camera));
    static_assert(offsetof(CameraInfo, view) == offsetof(org::modules::scene::Camera, view));
    static_assert(offsetof(CameraInfo, jitteredProjection) == offsetof(org::modules::scene::Camera, jitteredProjection));
    static_assert(offsetof(CameraInfo, viewProjection) == offsetof(org::modules::scene::Camera, viewProjection));
    static_assert(offsetof(CameraInfo, prevView) == offsetof(org::modules::scene::Camera, prevView));
    static_assert(offsetof(CameraInfo, prevUnjitteredProjection) == offsetof(org::modules::scene::Camera, prevUnjitteredProjection));
    static_assert(offsetof(CameraInfo, unjitteredProjection) == offsetof(org::modules::scene::Camera, unjitteredProjection));
    static_assert(offsetof(CameraInfo, clippingPlanes) == offsetof(org::modules::scene::Camera, clippingPlanes));
    static_assert(offsetof(CameraInfo, fov) == offsetof(org::modules::scene::Camera, fov));
    static_assert(offsetof(CameraInfo, depthBufferArrayIndex) == offsetof(org::modules::scene::Camera, depthBufferArrayIndex));
    static_assert(offsetof(CameraInfo, isOrtho) == offsetof(org::modules::scene::Camera, isOrtho));
    static_assert(offsetof(CameraInfo, uvScaleToNextPowerOfTwo) == offsetof(org::modules::scene::Camera, uvScaleToNextPowerOfTwo));
    static_assert(offsetof(CameraInfo, lodResY) == offsetof(org::modules::scene::Camera, lodResY));

    // Back to BasicRenderer's camera, for pass code that works on CameraInfo and XMMATRIX.
    inline CameraInfo AsCameraInfo(const org::modules::scene::Camera& camera) {
        CameraInfo result;
        std::memcpy(&result, &camera, sizeof(CameraInfo));
        return result;
    }

} // namespace br::render
