#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "VSM/VsmFrame.h"
#include "VSM/VsmUpgrades.h"

namespace org { class Resource; }
namespace org::modules { class IModuleHost; }

// What one frame build's virtual shadow map is made from.
namespace vsm {

class WriterRegistry;
class State;
struct DirectionalAtlas;

// The buffers a host's diagnostics look the VSM's up by. Every other resource is published under no name.
enum class DiagnosticBuffer : uint8_t {
    None,
    Stats,        // CLodVirtualShadowStats (VSM/VsmLayout.h)
    RuntimeState, // CLodVirtualShadowRuntimeState
};

// Lists one of the build's resources in the host's diagnostics, under its name and, for some, a buffer name.
using PublishResource = std::function<void(const std::shared_ptr<org::Resource>& resource, DiagnosticBuffer buffer)>;

struct BuildOptions {
    // The build's writers, gathered in registration order (BasicRenderer: FrameBuildOutputs::virtualShadowCasters; the CLod
    // shadow variant registers itself first).
    std::shared_ptr<WriterRegistry> writers;
    // The host's persistent atlas for this build (vsm::EnsureDirectionalAtlas). Without one that matches the build's settings,
    // the build makes its own.
    std::shared_ptr<const DirectionalAtlas> directionalVsm;
    // The host's frame: the primary camera, the shadow lights and their views (BasicRenderer: MakeBrVsmFrameSource).
    std::shared_ptr<const IFrameSource> frameSource;
    // The page upgrade requests the VSM admits (CLod streaming's: CLodVirtualShadowUpgrades). Empty: none.
    UpgradeQueue upgrades;
    // The host passes that read the shadow map this frame: the VSM's last pass runs before them.
    std::vector<std::string> receiverPasses;
    // The host whose services the VSM uses (VSM/VsmServices.h): its pipelines (required) and settings.
    org::modules::IModuleHost* host = nullptr;
    // The VSM's state (VSM/VsmTypes.h), shared with its writers: the writer registry's. Without one the build makes its own.
    std::shared_ptr<State> state;
    // Where the build lists its resources for the host's diagnostics. Empty: nowhere.
    PublishResource publishResource;
};

} // namespace vsm
