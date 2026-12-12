#include <Materials/MaterialsModule.h>

#include <cstddef>
#include <stdexcept>
#include <string_view>

#include <Materials/Materials.h>
#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/TextureService.h>

namespace materials {

namespace {

rhi::Format ToRhiFormat(TableFormat format)
{
    switch (format) {
    case TableFormat::R32_Float: return rhi::Format::R32_Float;
    case TableFormat::R32G32_Float: return rhi::Format::R32G32_Float;
    case TableFormat::R32G32B32A32_Float: return rhi::Format::R32G32B32A32_Float;
    }
    return rhi::Format::R32_Float;
}

} // namespace

Module::Module(org::modules::IModuleHost* host, ModuleOptions options)
    : org::modules::facade::Module(host), m_options(std::move(options))
{
    if (m_options.classifications.empty()) throw std::invalid_argument("materials::Module: no classification instance");
    for (const std::string& name : m_options.classifications)
        if (name.empty() || name.find("::") != std::string::npos || name.find('.') != std::string::npos)
            throw std::invalid_argument("materials::Module: classification name '" + name + "' is not one segment");
    m_surfaces.resize(m_options.classifications.size());
    // Persistent: the tables never change, so they are made once, here, and every build provides the same objects.
    auto* textures = host ? host->GetService<org::modules::ITextureService>() : nullptr;
    if (!textures) return;
    for (const LookupTable& table : LookupTables()) {
        org::modules::ResidentTextureDesc desc;
        desc.name = std::string(table.debugName);
        desc.usageHint = "Slab Lookup Resources";
        desc.format = ToRhiFormat(table.format);
        desc.width = table.width;
        desc.height = table.height;
        desc.channels = table.channels;
        desc.bytesPerTexel = table.channels * static_cast<uint32_t>(sizeof(float));
        desc.texels = std::as_bytes(table.texels);
        m_tables.emplace_back(std::string(table.name), textures->CreateResidentTexture(desc));
    }
}

void Module::Describe(org::modules::facade::ManifestBuilder& manifest)
{
    manifest.Name(std::string(kModuleName));
    for (size_t classification = 0; classification < m_options.classifications.size(); ++classification) {
        for (const surface::Target& target : surface::Targets()) {
            if (!surface::IsFrameTarget(target)) continue;
            const auto kind = target.format == surface::Format::Structured ? org::ResourceKind::Buffer : org::ResourceKind::Texture;
            manifest.Export(SurfaceExport(classification, target), kind, org::ResourceLifetime::Frame);
        }
    }
    for (const LookupTable& table : LookupTables())
        manifest.Export(std::string(table.name), org::ResourceKind::Texture, org::ResourceLifetime::Persistent);
}

void Module::ProvideExports(org::modules::facade::ExportSetup& exports)
{
    for (const auto& [name, table] : m_tables) exports.Provide(name, table);
    // The surfaces: made again only for another extent, so a host's graphs of one extent (its epochs) read one set.
    const auto extent = exports.RenderExtent();
    if (!extent) return; // no extent: a build that reads a surface fails naming the export
    std::scoped_lock lock(m_mutex);
    for (size_t classification = 0; classification < m_surfaces.size(); ++classification) {
        Surface& surface = m_surfaces[classification];
        if (surface.planes.empty() || surface.extent != extent) {
            surface.planes.clear();
            surface.extent = extent;
            surface::CreateTargets(extent.width, extent.height, [&](std::string_view name, std::shared_ptr<org::Resource> resource) {
                for (const surface::Target& target : surface::Targets()) {
                    if (target.name == name) {
                        surface.planes.emplace_back(SurfaceExport(classification, target), std::move(resource));
                        return;
                    }
                }
            });
        }
        for (const auto& [name, plane] : surface.planes) exports.Provide(name, plane);
    }
}

} // namespace materials
