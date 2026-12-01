#pragma once

// The "gui" extension table (ScriptGuiAbi.h) over Dear ImGui: what a host that draws an ImGui frame hands scenarios so
// they can draw menus. It acts on the current ImGui context, so the host calls ScriptHost::DrawGui between that
// context's NewFrame and Render. Link BasicRenderer::ScriptingRenderer.
//
//   options.extensions = [](std::string_view name, uint32_t version) -> const void* {
//       return name == BR_SCRIPT_GUI_EXTENSION && version <= BR_SCRIPT_GUI_VERSION ? &br::scripting::ImGuiScriptGuiTable() : nullptr;
//   };

#include "BasicRendererScripting/ScriptGuiAbi.h"

namespace br::scripting {

    const BRScriptGuiV1& ImGuiScriptGuiTable();

} // namespace br::scripting
