#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <ORGModuleServices/Modules/SceneContracts.h>

namespace org { class IHostExecutionData; }

namespace vsm {

// One view of the host's frame, as the VSM reads it: the primary camera (whose depth marks the pages receivers need) and the
// shadow views of the lights (a directional light's clipmap levels, a local light's faces).
struct FrameView {
    uint64_t id = 0;
    uint32_t cameraBufferIndex = 0;     // the view's row in the host's camera buffer
    bool primary = false;
    org::modules::scene::Camera camera{};
    // A clipmap level's page offset this frame, from the same snapshot as its camera (a clip scrolls in whole pages).
    int64_t pageOffsetX = 0;
    int64_t pageOffsetY = 0;
};

// The shadowed lights: each names its shadow views (FrameView::id), one per clipmap level or face.
struct DirectionalLight {
    float direction[3] = {0.0f, 0.0f, 0.0f};
    std::vector<uint64_t> viewIds;
};
struct LocalLight {
    uint32_t lightIndex = 0;  // the light's row in the host's light table
    uint32_t firstFace = 0;
    std::vector<uint64_t> viewIds;
};
struct ShadowLights {
    std::vector<DirectionalLight> directional;
    std::vector<LocalLight> local;
};

// What the VSM reads of the host's frame.
struct Frame {
    uint32_t renderWidth = 0;
    uint32_t renderHeight = 0;
    std::vector<FrameView> views;
    // Null when the host published no light table for the frame.
    std::shared_ptr<const ShadowLights> lights;
    // The world-space distance from the camera within which deformed (skinned, wind-animated) casters animate in shadows, as
    // the host has it: not clamped. Clipmap levels within it take the dynamic layer.
    float deformationShadowRadius = 0.0f;
};

struct RenderSize {
    uint32_t width = 0;
    uint32_t height = 0;
};

// The host's frame for the VSM's passes. hostData is the update, preparation or execution context's host data. Any thread.
class IFrameSource {
public:
    virtual ~IFrameSource() = default;
    // Null when hostData carries no frame.
    virtual std::shared_ptr<const Frame> ReadFrame(const org::IHostExecutionData* hostData) const = 0;
    // The frame's render size alone; zero without a frame.
    virtual RenderSize ReadRenderSize(const org::IHostExecutionData* hostData) const = 0;
};

} // namespace vsm
