#pragma once

// The materials module's shader roots, registered by one call (Materials_Overhaul_Plan.md OP6b.5): the module's shaders
// (kShaderPrefix), its generated programs (kProgramsShaderPrefix, MaterialProgramSources.h) and the slab kinds' dispatch
// (kKindsShaderPrefix, MaterialKinds.h), with the shader roots of the registered kinds. The host registers only its own prefix,
// kHostShaderPrefix, for its implementations of the module's HLSL interfaces.

#include <cstddef>
#include <filesystem>

namespace materials {

struct ShaderRootsDesc {
    // The folder the host staged the module's shader folders in: <stagedRoot>/MaterialsShaders (the module's shaders) and
    // <stagedRoot>/MaterialsKinds (the kinds stub, used while no kind is registered).
    std::filesystem::path stagedRoot;
    // A writable folder for generated shaders: <generatedRoot>/MaterialsPrograms (the program sources, created empty) and
    // <generatedRoot>/MaterialsKinds (the registered kinds' dispatch).
    std::filesystem::path generatedRoot;
};

struct ShaderRootsResult {
    // Kind registration was closed here, and this many registered closure kinds dispatch from kindsDirectory.
    std::size_t registeredClosureKinds = 0;
    std::filesystem::path kindsDirectory;
    // False when the registered kinds' dispatch could not be written (registered kinds will not compile).
    bool kindsWritten = true;
    // False when MaterialsKinds/ was already registered: registration was not closed and nothing above was done.
    bool kindsRegistered = false;
};

// Registers each prefix that is not registered yet (org::services::RegisterShaderIncludePrefix), in this order: MaterialsShaders/,
// MaterialsPrograms/, then MaterialsKinds/, which closes kind registration (slab::CloseKindRegistration) and writes the
// registered kinds' dispatch first. Call it before anything compiles: a prefix added later changes the keys of what compiles
// after it.
ShaderRootsResult RegisterShaderRoots(const ShaderRootsDesc& desc);

} // namespace materials
