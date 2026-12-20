#include <Materials/MaterialKinds.h>

#include <SlabCore/MaterialGraph.h>
#include <SlabCore/SlabThinMedium.h>

#include <fstream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>

namespace materials {

namespace {

    std::mutex& RootsMutex()
    {
        static std::mutex mutex;
        return mutex;
    }

    std::vector<KindShaderRoot>& Roots()
    {
        static std::vector<KindShaderRoot> roots;
        return roots;
    }

    void AddRoot(KindShaderRoot root)
    {
        if (root.prefix.empty()) {
            return;
        }
        std::lock_guard lock(RootsMutex());
        for (const KindShaderRoot& existing : Roots()) {
            if (existing.prefix == root.prefix) {
                return;
            }
        }
        Roots().push_back(std::move(root));
    }

} // namespace

void RegisterClosureKind(const slab::ClosureKindModel& kind, KindShaderRoot root)
{
    // The kind's node definition comes with it (Materials_Cutover.md stage 4e): documents and the material library build its
    // closures through this schema. A schema a document registered earlier must be the same definition.
    const slab::mg::KindSchema schema = slab::mg::RegisteredKindSchema(kind);
    const slab::mg::KindSchemaId existing = slab::mg::FindKindSchema(kind.Id());
    if (existing != slab::mg::kInvalid && !slab::mg::SameKindSchema(slab::mg::GetKindSchema(existing), schema)) {
        throw std::invalid_argument("RegisterClosureKind: a different schema is registered for " + std::string(kind.Name()));
    }
    slab::RegisterClosureKind(kind);
    if (existing == slab::mg::kInvalid) {
        slab::mg::RegisterKindSchema(schema);
    }
    AddRoot(std::move(root));
}

void RegisterExtensionKind(const slab::ExtensionKindModel& kind, KindShaderRoot root)
{
    // The extension's br_ext_* node definition comes with it (OP8.1, MaterialGraph.h RegisteredExtensionSchema), as a closure
    // kind's does. A schema a document registered earlier must be the same definition.
    const slab::mg::ExtensionSchema schema = slab::mg::RegisteredExtensionSchema(kind);
    const slab::mg::ExtensionSchemaId existing = slab::mg::FindExtensionSchema(kind.Id());
    if (existing != slab::mg::kInvalid && !slab::mg::SameExtensionSchema(slab::mg::GetExtensionSchema(existing), schema)) {
        throw std::invalid_argument("RegisterExtensionKind: a different schema is registered for " + std::string(kind.Name()));
    }
    slab::RegisterExtensionKind(kind);
    if (existing == slab::mg::kInvalid) {
        slab::mg::RegisterExtensionSchema(schema);
    }
    AddRoot(std::move(root));
}

void RegisterGltfExtensionKinds()
{
    // Their HLSL is under the module's own prefix (MaterialsShaders/include/), which every host registers: no root of their own.
    for (const slab::ExtensionKindModel* kind : { &slab::ThinFilmExtension(), &slab::AnisotropyExtension() }) {
        if (slab::FindExtensionKind(kind->Name()) == nullptr) {
            RegisterExtensionKind(*kind, {});
        }
    }
}

void RegisterBuiltInExtensionKinds()
{
    RegisterGltfExtensionKinds();
    for (const slab::ExtensionKindModel* kind : { &slab::F82Extension(), &slab::InteriorExtension(), &slab::DiffuseTransmissionExtension(),
        &slab::SubsurfaceExtension(), &slab::SpecularTransmissionExtension() }) {
        if (slab::FindExtensionKind(kind->Name()) == nullptr) {
            RegisterExtensionKind(*kind, {});
        }
    }
}

void RegisterThinMediumKind()
{
    if (slab::FindClosureKind(slab::ThinMediumKind().Name()) == nullptr) {
        RegisterClosureKind(slab::ThinMediumKind(), {});
    }
}

bool GltfExtensionKindsRegistered()
{
    return slab::FindExtensionKind(slab::ThinFilmExtension().Name()) == &slab::ThinFilmExtension()
        && slab::FindExtensionKind(slab::AnisotropyExtension().Name()) == &slab::AnisotropyExtension();
}

std::vector<KindShaderRoot> RegisteredKindShaderRoots()
{
    std::lock_guard lock(RootsMutex());
    return Roots();
}

bool WriteRegisteredKindsHlsl(const std::filesystem::path& directory)
{
    const std::string text = slab::GenerateRegisteredKindsHlsl();
    const std::filesystem::path path = directory / std::string(kRegisteredKindsFile);
    {
        std::ifstream in(path, std::ios::binary);
        if (in) {
            const std::string existing((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (existing == text) {
                return true; // unchanged: keep its timestamp
            }
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return static_cast<bool>(out);
}

} // namespace materials
