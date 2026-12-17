#pragma once

#include <memory>

#include "Interfaces/IResourceResolver.h"
#include "Render/ResourceRegistry.h"
#include "Resources/PixelBuffer.h"

namespace br::render {

// A texture that a pass declared by name and hands to an SDK as an object. The name may stand for a plain texture or for a
// versioned one (a cross-epoch transient, ORGModuleServices/FrameTransients.h), whose current version is read at each Get:
// only for a pass that is recorded at its execution (PassBuilder::RecordAtExecution), where that version is the bound one.
class NamedTexture {
public:
    static NamedTexture Request(const org::ResourceRegistryView& registry, const org::ResourceIdentifier& id) {
        NamedTexture result;
        result.m_resolver = registry.FindResolver(id);
        if (!result.m_resolver) result.m_texture = registry.RequestSharedAs<org::PixelBuffer>(id);
        return result;
    }
    std::shared_ptr<org::PixelBuffer> Get() const {
        if (!m_resolver) return m_texture;
        auto resources = m_resolver->Resolve();
        return resources.empty() ? nullptr : std::dynamic_pointer_cast<org::PixelBuffer>(resources.front());
    }

private:
    std::shared_ptr<org::PixelBuffer> m_texture;
    std::shared_ptr<org::IResourceResolver> m_resolver;
};

} // namespace br::render
