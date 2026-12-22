#pragma once

// BasicRenderer's implementations of the hair shader interfaces (hair.view, hair.scene, hair.lighting,
// hair.surface.write, hair.surface.read, hair.shadowcaster, hair.wind). The module documents each interface in
// Plugins/Hair/shaders/interfaces/; the renderer's HLSL for them is in shaders/host/hair/, beside its implementations of the
// other modules' interfaces.

#include <ORGModuleServices/Modules/ModuleHost.h>

#include <filesystem>

namespace br::render {

// Registers every interface with the host's shader interface service: its include path, the renderer resources its HLSL names
// (with access, optionality and mips) and its defines. Also registers, with the host's pipeline service, the shader roots the
// hair shaders reach those files through: "HairHost/" (kHairHostShaderPrefix) for hostShaderDir, and "ORGModuleServices/" for
// the module ABI headers staged in shaderDir/ORGModuleServices, unless the prefix is registered already. shaderDir is the
// staged hair shader folder, HairShaders/ in the runtime root; hostShaderDir is the renderer's shaders/host/hair/ there. Call it
// before the hair extension declares its passes. Registers nothing on a host without both services; throws
// std::invalid_argument when the host refuses a root.
void RegisterBrHairShaderInterfaces(org::modules::IModuleHost& host, const std::filesystem::path& shaderDir,
    const std::filesystem::path& hostShaderDir);

} // namespace br::render
