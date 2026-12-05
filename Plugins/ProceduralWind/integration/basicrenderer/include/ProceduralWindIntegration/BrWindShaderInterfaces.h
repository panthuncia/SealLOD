#pragma once

// BasicRenderer's implementations of the procedural wind shader interfaces (wind.scene.v1, wind.view.v1). The module
// documents each in Plugins/ProceduralWind/shaders/interfaces/; the renderer's HLSL for them is in
// integration/basicrenderer/shaders/, staged into WindShaders/WindHost/ beside the wind shaders (CMakeLists.txt).

#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include <filesystem>

namespace br::wind {

// Registers both interfaces: their include paths and the renderer resources their HLSL names, with access. Also registers
// the shader include prefixes the wind shaders reach those files through: "WindShaders/" for shaderDir itself (so that the
// renderer's shaders/include/dynamicWindShared.hlsli, which forwards to the module's contract, resolves in every shader that
// includes it, whether or not the wind extension is in the pipeline), "WindHost/" for shaderDir/WindHost, and
// "ORGModuleServices/" for the module ABI headers staged in shaderDir/ORGModuleServices unless the prefix is registered
// already. shaderDir is the staged wind shader folder, WindShaders/ in the runtime root. Call it before any shader that
// includes the wind contract compiles, and before the wind extension declares its passes.
void RegisterBrWindShaderInterfaces(org::modules::IShaderInterfaceService& service, const std::filesystem::path& shaderDir);

} // namespace br::wind
