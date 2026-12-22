#pragma once

// BasicRenderer's side of the hair plugin's scene access (IHairSceneSource): the flecs scene, the renderer's per-entity render
// state, skeletons and mesh collision proxies. Compiled into
// BrHairIntegration (CMakeLists.txt beside it).

#include "ORGHair/HairRuntime.h"
#include "ORGHair/HairSceneSource.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Renderer;
struct UpdateContext;

namespace br::render {

class BrHairSceneSource final : public org::hair::IHairSceneSource {
public:
    // The renderer must outlive the source and every subscription it hands out.
    explicit BrHairSceneSource(Renderer& renderer) : m_renderer(renderer) {}

    // Renderer::AddSceneMutationHook: the callback runs inside Renderer::Update, where no asynchronous scene update is
    // touching the scene.
    org::hair::HairSceneSubscription SubscribeSceneUpdates(std::function<void(org::hair::IHairSceneQuery&)> callback) override;
    // br::extensions::FindSceneEntityRenderState, for the target's Components::StableSceneID.
    std::optional<org::hair::HairTargetRenderState> FindRenderState(org::hair::HairSceneHandle target) const override;
    // br::extensions::RequestMeshCollisionProxies and FindMeshCollisionProxies.
    void RequestMeshProxies(std::string sourcePathPart, std::uint32_t maxTriangles) override;
    std::vector<org::hair::HairMeshProxy> FindSourceMeshProxies(std::string_view sourcePathPart) const override;

private:
    Renderer& m_renderer;
};

// The transform rows the frame binds: the published version of Builtin::PerObjectBuffer (PublishedObjectBufferState,
// kObjectPerObjectVariant), whose PerObjectCB rows begin with the model and previous model matrix, and its CPU image.
org::hair::HairFrameObjects BrFrameObjects(const UpdateContext& context);

} // namespace br::render
