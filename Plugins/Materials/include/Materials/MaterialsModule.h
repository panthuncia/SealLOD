#pragma once
// The materials module as a graph module (BasicRenderer docs/material/Module_Resource_Ownership.md §4; plan OP6b.3): the
// resources it makes and exports, by lifetime class.
//   - Frame: each classification instance's surface (SurfaceContract.h's planes but the record pool and cursor), made at the
//     build's render extent and kept while the extent stays, so every graph of one extent (a host's epochs) shares one set.
//   - Persistent: the closure lookup tables (Materials.h res::Slab::*), made once through the host's texture service
//     (org::modules::ITextureService) with their contents.
// The host adds the module's extension to every graph that reads them (ExtensionFactory) and binds the export names to its
// own, or reads them by the module's names. The module adds no passes yet: the host builds the classification and evaluation
// passes (MaterialEvaluation.h), which declare the exports by the host's names.
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <Materials/SurfaceContract.h>
#include <ORGModuleServices/Facade/Module.h>

namespace org::modules { class IModuleHost; }
namespace org { class Resource; }

namespace materials {

inline constexpr std::string_view kModuleName = "Materials";

struct ModuleOptions {
    // The classification instances the host runs, the primary first: one over the visibility buffer, and any other over its
    // own samples (BasicRenderer's reflection hits). Each has a surface of its own. A name is one segment: no "::", no dots.
    std::vector<std::string> classifications{ "Main" };
};

class Module final : public org::modules::facade::Module {
public:
    // Makes the lookup tables through the host's texture service, on the calling thread (the host's thread that may upload).
    // Without the service they are not made, and a build that reads them fails naming the export.
    Module(org::modules::IModuleHost* host, ModuleOptions options);
    static std::shared_ptr<Module> Create(org::modules::IModuleHost* host, ModuleOptions options = {}) {
        return std::make_shared<Module>(host, std::move(options));
    }

    const ModuleOptions& Options() const noexcept { return m_options; }
    // A classification's export name for a surface plane (surface::ExportName).
    std::string SurfaceExport(size_t classification, const surface::Target& target) const {
        return surface::ExportName(m_options.classifications.at(classification), classification == 0, target);
    }

    void Describe(org::modules::facade::ManifestBuilder& manifest) override;
    void ProvideExports(org::modules::facade::ExportSetup& exports) override;
    void AddPasses(org::modules::facade::PassList&) override {}

private:
    struct Surface {
        org::RenderGraph::RenderExtent extent{};
        std::vector<std::pair<std::string, std::shared_ptr<org::Resource>>> planes; // export name, plane
    };

    ModuleOptions m_options;
    std::vector<std::pair<std::string, std::shared_ptr<org::Resource>>> m_tables; // export name, table
    std::mutex m_mutex; // graphs build on the host's build threads
    std::vector<Surface> m_surfaces; // per classification
};

} // namespace materials
