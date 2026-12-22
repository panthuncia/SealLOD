#pragma once

// How BasicRenderer binds the hair module's names (HairExtension::GetManifest): its logical imports to BasicRenderer's
// resources, its symbolic anchors to BasicRenderer's pass names and its symbolic epochs to BasicRenderer's frame epochs.
// Pass the result to PipelineRecipe::AddExtension with the extension.

#include "Render/RenderGraph/ModuleBindings.h"

namespace br::render {

org::ModuleBindings MakeBrHairBindings();

} // namespace br::render
