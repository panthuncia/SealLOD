#include "ProceduralWindIntegration/BrProceduralWindExtension.h"

#include "ProceduralWindIntegration/BrWindSceneSource.h"

#include <utility>

namespace br::wind {

std::unique_ptr<ProceduralWindExtension> MakeBrProceduralWindExtension(std::shared_ptr<ProceduralWindRuntime> runtime,
    org::modules::IModuleHost* host, std::filesystem::path shaderDirectory)
{
    // The scene source holds no state: one serves every graph.
    static const std::shared_ptr<const IWindSceneSource> scene = std::make_shared<BrWindSceneSource>();
    ProceduralWindExtensionDesc desc;
    desc.shaderDirectory = std::move(shaderDirectory);
    desc.scene = scene;
    return std::make_unique<ProceduralWindExtension>(std::move(runtime), host, std::move(desc));
}

} // namespace br::wind
