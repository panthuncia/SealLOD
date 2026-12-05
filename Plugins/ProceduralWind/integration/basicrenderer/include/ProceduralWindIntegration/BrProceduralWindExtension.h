#pragma once

// The procedural wind module's extension over BasicRenderer's scene (BrWindSceneSource). Register it with
// PipelineRecipe::AddExtension and MakeBrWindBindings(), after RegisterBrWindShaderInterfaces.

#include "ProceduralWind/ProceduralWindExtension.h"

#include <filesystem>
#include <memory>

namespace org::modules { class IModuleHost; }

namespace br::wind {

// host: must outlive the extension (BasicRenderer: a br::BrModuleHost). shaderDirectory: the staged WindShaders/ folder, or
// empty when RegisterBrWindShaderInterfaces registered the "WindShaders/" prefix already.
std::unique_ptr<ProceduralWindExtension> MakeBrProceduralWindExtension(std::shared_ptr<ProceduralWindRuntime> runtime,
    org::modules::IModuleHost* host, std::filesystem::path shaderDirectory = {});

} // namespace br::wind
