#pragma once

#include <filesystem>

namespace br::runtime {

// The folder with shaders/ and the modules' staged trees, which hold the MaterialX libraries too (MaterialsShaders/mtlx,
// TerrainShaders): the executable's, or BR_SHADER_ROOT's when set, so an executable kept from another build reads its own.
const std::filesystem::path& ShaderSourceRoot();

} // namespace br::runtime

// Exports which of the renderer's folders an executable takes from the environment, as one space-separated text, so a tool can
// read it without starting the executable (SARP's scripts/materials_gate.py: an executable without the export ignores a flag it does not
// know and starts rendering). Once, at namespace scope in the application's main file: BR_SHADER_ROOT covers every folder
// ShaderSourceRoot() names, so an application that says it registers its own shader folders under that root.
#define BR_EXPORT_ENVIRONMENT_OVERRIDES() \
    extern "C" { __declspec(dllexport) extern const char BrEnvironmentOverrides[] = "BR_SHADER_ROOT"; }
