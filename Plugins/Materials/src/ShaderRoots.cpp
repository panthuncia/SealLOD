#include <Materials/ShaderRoots.h>

#include <Materials/MaterialKinds.h>
#include <Materials/MaterialProgramSources.h>
#include <Materials/Materials.h>

#include <ORGModuleServices/Programs/ShaderIncludePrefixes.h>

#include <SlabCore/SlabKinds.h>

#include <string>
#include <string_view>
#include <system_error>

namespace materials {

namespace {

bool HasPrefix(std::string_view prefix)
{
    for (const auto& entry : org::services::ShaderIncludePrefixes())
        if (entry.prefix == prefix) return true;
    return false;
}

void RegisterIfFree(std::string_view prefix, const std::filesystem::path& directory)
{
    if (!HasPrefix(prefix)) org::services::RegisterShaderIncludePrefix(std::string(prefix), directory);
}

std::filesystem::path PrefixFolder(std::string_view prefix)
{
    while (!prefix.empty() && prefix.back() == '/') prefix.remove_suffix(1);
    return std::filesystem::path(std::string(prefix));
}

} // namespace

ShaderRootsResult RegisterShaderRoots(const ShaderRootsDesc& desc)
{
    ShaderRootsResult result;
    RegisterIfFree(kShaderPrefix, desc.stagedRoot / PrefixFolder(kShaderPrefix));
    // Compiled programs (MaterialProgramSources.h): the folder is registered up front, empty or not, so the prefix table is fixed.
    if (!HasPrefix(kProgramsShaderPrefix)) {
        const std::filesystem::path programs = desc.generatedRoot / PrefixFolder(kProgramsShaderPrefix);
        std::error_code error;
        std::filesystem::create_directories(programs, error);
        org::services::RegisterShaderIncludePrefix(kProgramsShaderPrefix, programs);
    }
    // The slab kinds: registration closes here, before anything compiles, so every slab consumer sees one set of kinds. With
    // none registered, MaterialsKinds/ is the staged stub; with some, the dispatch generated for them and each kind's own root.
    if (HasPrefix(kKindsShaderPrefix)) return result;
    result.kindsRegistered = true;
    // The module's own extension kinds, THIN_FILM, ANISOTROPY, F82 and INTERIOR, are built in (OP10 Q2, OP10.1, OP10.2 and
    // OP10.4): every host gets them, so OpenPBR, standard_surface and glTF thin films, anisotropy and metal edge tints render
    // everywhere. Their Fresnel and Frame dispatch is compiled into every slab-lighting shader; tiles without extensions skip it
    // by classification (cost measured in OP10.1). Lighting skips INTERIOR: it describes the medium beneath a closure.
    RegisterBuiltInExtensionKinds();
    slab::CloseKindRegistration();
    result.kindsDirectory = desc.stagedRoot / PrefixFolder(kKindsShaderPrefix);
    if (slab::HasRegisteredKinds()) {
        result.kindsDirectory = desc.generatedRoot / PrefixFolder(kKindsShaderPrefix);
        result.kindsWritten = WriteRegisteredKindsHlsl(result.kindsDirectory);
        for (const KindShaderRoot& root : RegisteredKindShaderRoots()) RegisterIfFree(root.prefix, root.directory);
        for (const slab::ClosureKindModel* kind : slab::ClosureKinds())
            result.registeredClosureKinds += slab::IsRegisteredKindId(uint32_t(kind->Id())) ? 1u : 0u;
    }
    org::services::RegisterShaderIncludePrefix(std::string(kKindsShaderPrefix), result.kindsDirectory);
    return result;
}

} // namespace materials
