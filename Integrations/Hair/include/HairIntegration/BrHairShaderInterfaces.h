#pragma once

// BasicRenderer's implementations of the hair shader interfaces (hair.view.v1, hair.scene.v1, hair.lighting.v1,
// hair.surface.write.v1, hair.surface.read.v1, hair.shadowcaster.v1, hair.wind.v1). The module documents each interface in
// Plugins/Hair/shaders/interfaces/; the renderer's HLSL for them is in Integrations/Hair/shaders/, staged into
// HairShaders/HairHost/ beside the hair shaders (Integrations/Hair/CMakeLists.txt).

#include <ORGModuleServices/Modules/ModuleHost.h>

#include <filesystem>

namespace br::hair {

// Registers every interface with the host's shader interface service: its include path, the renderer resources its HLSL names
// (with access, optionality and mips) and its defines. Also registers, with the host's pipeline service, the shader roots the
// hair shaders reach those files through: "HairHost/" (kHairHostShaderPrefix) for shaderDir/HairHost, and "ORGModuleServices/"
// for the module ABI headers staged in shaderDir/ORGModuleServices, unless the prefix is registered already. shaderDir is the
// staged hair shader folder, HairShaders/ in the runtime root. Call it before the hair extension declares its passes.
// Registers nothing on a host without both services; throws std::invalid_argument when the host refuses a root.
void RegisterBrHairShaderInterfaces(org::modules::IModuleHost& host, const std::filesystem::path& shaderDir);

} // namespace br::hair
