#pragma once

// BasicRenderer's side of the hair plugin's scene access (IHairSceneSource): the flecs scene, the renderer's per-entity render
// state, skeletons and mesh collision proxies. It moves into BasicRenderer when the plugin is extracted; until then it is
// compiled into HairPlugin (Plugins/Hair/CMakeLists.txt).

#include "Hair/HairRuntime.h"
#include "Hair/HairSceneSource.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Renderer;
struct UpdateContext;

namespace br::hair {

class BrHairSceneSource final : public IHairSceneSource {
public:
    // The renderer must outlive the source and every subscription it hands out.
    explicit BrHairSceneSource(Renderer& renderer) : m_renderer(renderer) {}

    // Renderer::AddSceneMutationHook: the callback runs inside Renderer::Update, where no asynchronous scene update is
    // touching the scene.
    HairSceneSubscription SubscribeSceneUpdates(std::function<void(IHairSceneQuery&)> callback) override;
    // br::extensions::FindSceneEntityRenderState, for the target's Components::StableSceneID.
    std::optional<HairTargetRenderState> FindRenderState(HairSceneHandle target) const override;
    // br::extensions::RequestMeshCollisionProxies and FindMeshCollisionProxies.
    void RequestMeshProxies(std::string sourcePathPart, std::uint32_t maxTriangles) override;
    std::vector<HairMeshProxy> FindSourceMeshProxies(std::string_view sourcePathPart) const override;

private:
    Renderer& m_renderer;
};

// The transform rows the frame binds: the published version of Builtin::PerObjectBuffer (PublishedObjectBufferState,
// kObjectPerObjectVariant), whose PerObjectCB rows begin with the model and previous model matrix, and its CPU image.
HairFrameObjects BrFrameObjects(const UpdateContext& context);

} // namespace br::hair
