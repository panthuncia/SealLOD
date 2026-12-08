#include "BasicRenderer/Runtime/Detail/SlabLookupResources.h"

#include <cstring>
#include <string_view>
#include <vector>

#include <OpenRenderGraph/OpenRenderGraph.h>

#include <Materials/Materials.h>

#include "Assets/Textures/TextureFactory.h"
#include "Resources/PixelBuffer.h"

namespace {

    rhi::Format TableFormat(materials::TableFormat format)
    {
        switch (format) {
        case materials::TableFormat::R32_Float: return rhi::Format::R32_Float;
        case materials::TableFormat::R32G32_Float: return rhi::Format::R32G32_Float;
        case materials::TableFormat::R32G32B32A32_Float: return rhi::Format::R32G32B32A32_Float;
        }
        return rhi::Format::R32_Float;
    }

    std::shared_ptr<org::PixelBuffer> CreateTableTexture(const TextureFactory& textureFactory, const materials::LookupTable& table)
    {
        const rhi::Format format = TableFormat(table.format);
        org::TextureDescription desc{};
        desc.channels = static_cast<uint16_t>(table.channels);
        desc.format = format;
        desc.hasSRV = true;
        desc.srvFormat = format;
        org::ImageDimensions dims{};
        dims.width = table.width;
        dims.height = table.height;
        dims.rowPitch = static_cast<uint64_t>(table.width) * table.channels * sizeof(float);
        dims.slicePitch = dims.rowPitch * table.height;
        desc.imageDimensions.push_back(dims);

        auto bytes = std::make_shared<std::vector<uint8_t>>(table.texels.size_bytes());
        std::memcpy(bytes->data(), table.texels.data(), bytes->size());
        TextureFactory::TextureInitialData initialData;
        initialData.subresources.push_back(std::move(bytes));

        auto texture = textureFactory.CreateAlwaysResidentPixelBuffer(desc, std::move(initialData), table.debugName);
        org::memory::SetResourceUsageHint(*texture, "Slab Lookup Resources");
        return texture;
    }

} // namespace

SlabLookupResources CreateSlabLookupResources(const TextureFactory& textureFactory)
{
    SlabLookupResources resources;
    for (const materials::LookupTable& table : materials::LookupTables()) {
        resources.tables.push_back({ table.name, CreateTableTexture(textureFactory, table) });
    }
    return resources;
}
