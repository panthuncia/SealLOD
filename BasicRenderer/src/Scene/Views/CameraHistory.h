#pragma once

// The one place where a renderer camera's current values become its previous ones, and where a frame is found to be a cut.
// Ingestion copies the scene's camera over the renderer's (KeepCameraHistory), then the frame's camera sync gives it the
// frame's matrices (AdvanceCameraHistory), once per frame.

#include <DirectXMath.h>

#include "BasicRenderer/Scene/Components.h"

namespace br::render {

// How far a camera moves in one frame before it counts as a cut, in renderer world units: whatever the scene is made in, which
// is Skyrim units in SARP (1000 are about 14 m) and metres in the demo. Well above what flying covers in one frame, also at low
// frame rates. A shorter cut needs Scene::RequestHistoryReset. The projection never decides it: zooming keeps the history.
inline constexpr float kCameraCutDistance = 1000.0f;

// `sceneCamera` with what AdvanceCameraHistory wrote to `existing`: the scene's camera does not keep the rendered matrices.
inline Components::Camera KeepCameraHistory(Components::Camera sceneCamera, const Components::Camera& existing) {
    sceneCamera.info.view = existing.info.view;
    sceneCamera.info.viewInverse = existing.info.viewInverse;
    sceneCamera.info.prevView = existing.info.prevView;
    sceneCamera.info.jitteredProjection = existing.info.jitteredProjection;
    sceneCamera.info.prevJitteredProjection = existing.info.prevJitteredProjection;
    sceneCamera.info.prevUnjitteredProjection = existing.info.prevUnjitteredProjection;
    sceneCamera.info.viewProjection = existing.info.viewProjection;
    sceneCamera.info.projectionInverse = existing.info.projectionInverse;
    sceneCamera.info.positionWorldSpace = existing.info.positionWorldSpace;
    sceneCamera.jitterPixelSpace = existing.jitterPixelSpace;
    sceneCamera.jitterNDC = existing.jitterNDC;
    sceneCamera.cut = existing.cut;
    sceneCamera.rendered = existing.rendered;
    return sceneCamera;
}

// Takes the frame's matrices; the last frame's become the previous ones. Sets Camera::cut. A camera's first frame is a cut that
// starts where it is.
inline void XM_CALLCONV AdvanceCameraHistory(Components::Camera& camera, DirectX::FXMMATRIX view, DirectX::CXMMATRIX viewInverse,
    DirectX::CXMMATRIX unjitteredProjection, DirectX::CXMMATRIX jitteredProjection) {
    auto& info = camera.info;
    auto& rendered = camera.rendered;
    const DirectX::XMVECTOR step = DirectX::XMVectorSubtract(viewInverse.r[3], info.viewInverse.r[3]);
    camera.cut = !rendered.valid || rendered.historySerial != camera.historySerial
        || DirectX::XMVectorGetX(DirectX::XMVector3Length(step)) > kCameraCutDistance;

    info.prevView = rendered.valid ? info.view : view;
    info.prevJitteredProjection = rendered.valid ? info.jitteredProjection : jitteredProjection;
    info.prevUnjitteredProjection = rendered.valid ? rendered.unjitteredProjection : unjitteredProjection;

    info.view = view;
    info.viewInverse = viewInverse;
    info.unjitteredProjection = unjitteredProjection;
    info.jitteredProjection = jitteredProjection;
    info.viewProjection = DirectX::XMMatrixMultiply(view, jitteredProjection);
    info.projectionInverse = DirectX::XMMatrixInverse(nullptr, jitteredProjection);

    rendered = { .valid = true, .historySerial = camera.historySerial, .unjitteredProjection = unjitteredProjection };
}

} // namespace br::render
