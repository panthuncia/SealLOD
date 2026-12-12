#pragma once

class TextureFactory;

namespace br {

// The factory the renderer's module texture service makes textures with (GetModuleTextureService, BrModuleHost.h). The
// renderer sets it once it has one and clears it before the factory goes. Owner thread.
void SetModuleTextureFactory(const TextureFactory* factory);

} // namespace br
