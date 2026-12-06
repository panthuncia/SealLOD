#include "VSM/VsmManifest.h"

#include <string>

#include "Render/RenderGraph/ModuleBindings.h"

#include "VSM/VsmNames.h"
#include "VSM/VsmWriter.h"

namespace vsm {

const org::ModuleManifest& Manifest()
{
    static const org::ModuleManifest manifest = [] {
        org::ModuleManifest m;
        m.module = "VirtualShadows";
        m.imports = {
            { .logical = std::string(VsmIn::View::Cameras), .required = true, .kind = org::ResourceKind::Buffer },
            { .logical = std::string(VsmIn::View::FrameConstants), .required = true, .kind = org::ResourceKind::Buffer },
            { .logical = std::string(VsmIn::View::PrimaryLinearDepth), .required = true, .kind = org::ResourceKind::Texture },
        };
        m.anchorsUsed = { std::string(kHostAnchorFrameBegin) };
        m.anchorsExported = { std::string(kAnchorPrepare), std::string(kAnchorRasterBegin), std::string(kAnchorRasterEnd),
            std::string(kAnchorFinalize) };
        org::ValidateModuleManifest(m);
        return m;
    }();
    return manifest;
}

} // namespace vsm
