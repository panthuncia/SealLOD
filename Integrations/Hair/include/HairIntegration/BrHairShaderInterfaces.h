#pragma once

// BasicRenderer's implementations of the hair shader interfaces (hair.view.v1, hair.scene.v1, hair.lighting.v1,
// hair.surface.write.v1, hair.surface.read.v1, hair.shadowcaster.v1, hair.wind.v1). The module documents each interface in
// Plugins/Hair/shaders/interfaces/; the renderer's HLSL for them is in Integrations/Hair/shaders/, staged into
// HairShaders/HairHost/ beside the hair shaders (Integrations/Hair/CMakeLists.txt).

#include <ORGModuleServices/Modules/ShaderInterfaceService.h>

#include <filesystem>

namespace br::hair {

// Registers every interface: its include path, the renderer resources its HLSL names (with access, optionality and mips)
// and its defines. Also registers the shader include prefixes the hair shaders reach those files through: "HairHost/" for
// shaderDir/HairHost, and "ORGModuleServices/" for the module ABI headers staged in shaderDir/ORGModuleServices, unless
// the prefix is registered already. shaderDir is the staged hair shader folder, HairShaders/ in the runtime root. Call it
// before the hair extension declares its passes.
void RegisterBrHairShaderInterfaces(org::modules::IShaderInterfaceService& service, const std::filesystem::path& shaderDir);

} // namespace br::hair
