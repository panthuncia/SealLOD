#pragma once

// How BasicRenderer binds the procedural wind module's names (ProceduralWindExtension::GetManifest, kWindExports): its
// logical imports to BasicRenderer's resources, its exports to the names BasicRenderer's readers (CLod culling, the software
// rasterizer, hair's bindings, SARP's grass) already use, its symbolic anchors to BasicRenderer's pass names and its symbolic
// epochs to BasicRenderer's frame epochs. Pass the result to PipelineRecipe::AddExtension with the extension.

#include "Render/RenderGraph/ModuleBindings.h"

#include <BasicRenderer/Extensions/DynamicWindField.h>

namespace br::wind {

org::ModuleBindings MakeBrWindBindings();

// The renderer's names of the field the module exports (Extensions/DynamicWindField.h), for consumers that must not depend
// on the module and name it the renderer's way (SARP's grass). The module itself registers Wind::FieldSlice0 and the rest,
// and MakeBrWindBindings maps those onto these.
inline constexpr const char* DynamicWindFieldSlice0ResourceName = br::extensions::DynamicWindFieldSlice0ResourceName;
inline constexpr const char* DynamicWindFieldSlice1ResourceName = br::extensions::DynamicWindFieldSlice1ResourceName;
inline constexpr const char* DynamicWindFrameStateResourceName = br::extensions::DynamicWindFrameStateResourceName;

// The renderer's names of the visible skeleton tables (CLod culling and the software rasterizer read the membership).
inline constexpr const char* DynamicWindVisibleSkeletonsResourceName = "Builtin::DynamicWind::VisibleSkeletons";
inline constexpr const char* DynamicWindVisibleSkeletonCounterResourceName = "Builtin::DynamicWind::VisibleSkeletonCounter";
inline constexpr const char* DynamicWindVisibleSkeletonMembershipResourceName = "Builtin::DynamicWind::VisibleSkeletonMembership";

} // namespace br::wind
