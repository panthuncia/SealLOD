#pragma once

namespace org { struct ModuleManifest; }

namespace vsm {

// The VSM extension's manifest ("VirtualShadows"): the host views it imports (VsmIn::View::*, VSM/VsmNames.h), the host anchor it
// places its first pass against (kHostAnchorFrameBegin) and the anchors it gives writers (VSM/VsmWriter.h). The passes writers
// add under its scope bring their own imports.
const org::ModuleManifest& Manifest();

} // namespace vsm
