#include "BasicRendererScripting/ImGuiScriptGui.h"

#include <imgui.h>

#include <algorithm>
#include <cstring>

namespace br::scripting {

    namespace {

        const char* OrEmpty(const char* text) { return text ? text : ""; }

        int32_t BR_SCRIPT_CALL BeginWindow(void*, const char* title, int32_t flags, const float* placement)
        {
            ImGuiWindowFlags imguiFlags = 0;
            if (flags & BR_GUI_WINDOW_AUTO_RESIZE) imguiFlags |= ImGuiWindowFlags_AlwaysAutoResize;
            if (flags & BR_GUI_WINDOW_NO_COLLAPSE) imguiFlags |= ImGuiWindowFlags_NoCollapse;
            if (flags & BR_GUI_WINDOW_NO_MOVE) imguiFlags |= ImGuiWindowFlags_NoMove;
            if (flags & BR_GUI_WINDOW_NO_TITLE) imguiFlags |= ImGuiWindowFlags_NoTitleBar;
            if (placement) {
                ImGui::SetNextWindowPos(ImVec2(placement[0], placement[1]), ImGuiCond_FirstUseEver);
                if (placement[2] > 0.0f && placement[3] > 0.0f) ImGui::SetNextWindowSize(ImVec2(placement[2], placement[3]), ImGuiCond_FirstUseEver);
            }
            return ImGui::Begin(OrEmpty(title), nullptr, imguiFlags) ? 1 : 0;
        }
        void BR_SCRIPT_CALL EndWindow(void*) { ImGui::End(); }
        void BR_SCRIPT_CALL TextLine(void*, const char* text) { ImGui::TextUnformatted(OrEmpty(text)); }
        void BR_SCRIPT_CALL TextColored(void*, uint32_t color, const char* text)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::TextUnformatted(OrEmpty(text));
            ImGui::PopStyleColor();
        }
        int32_t BR_SCRIPT_CALL Button(void*, const char* label) { return ImGui::Button(OrEmpty(label)) ? 1 : 0; }
        int32_t BR_SCRIPT_CALL Checkbox(void*, const char* label, int32_t* value)
        {
            bool checked = value && *value != 0;
            const bool changed = ImGui::Checkbox(OrEmpty(label), &checked);
            if (value) *value = checked ? 1 : 0;
            return changed ? 1 : 0;
        }
        int32_t BR_SCRIPT_CALL SliderFloat(void*, const char* label, float* value, float minimum, float maximum, const char* format, int32_t logarithmic)
        {
            if (!value) return 0;
            return ImGui::SliderFloat(OrEmpty(label), value, minimum, maximum, format && *format ? format : "%.3f",
                       logarithmic ? ImGuiSliderFlags_Logarithmic : ImGuiSliderFlags_None)
                ? 1 : 0;
        }
        int32_t BR_SCRIPT_CALL SliderInt(void*, const char* label, int32_t* value, int32_t minimum, int32_t maximum)
        {
            return value && ImGui::SliderInt(OrEmpty(label), value, minimum, maximum) ? 1 : 0;
        }
        int32_t BR_SCRIPT_CALL DragFloat3(void*, const char* label, float* xyz, float speed)
        {
            return xyz && ImGui::DragFloat3(OrEmpty(label), xyz, speed) ? 1 : 0;
        }
        int32_t BR_SCRIPT_CALL InputText(void*, const char* label, char* buffer, int32_t capacity)
        {
            if (!buffer || capacity <= 0) return 0;
            return ImGui::InputText(OrEmpty(label), buffer, static_cast<size_t>(capacity)) ? 1 : 0;
        }
        int32_t BR_SCRIPT_CALL Combo(void*, const char* label, int32_t* current, const char* items)
        {
            if (!current || !items) return 0;
            return ImGui::Combo(OrEmpty(label), current, items) ? 1 : 0;
        }
        int32_t BR_SCRIPT_CALL CollapsingHeader(void*, const char* label, int32_t defaultOpen)
        {
            return ImGui::CollapsingHeader(OrEmpty(label), defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None) ? 1 : 0;
        }
        int32_t BR_SCRIPT_CALL TreeNode(void*, const char* label) { return ImGui::TreeNode(OrEmpty(label)) ? 1 : 0; }
        void BR_SCRIPT_CALL TreePop(void*) { ImGui::TreePop(); }
        int32_t BR_SCRIPT_CALL Selectable(void*, const char* label, int32_t selected) { return ImGui::Selectable(OrEmpty(label), selected != 0) ? 1 : 0; }
        void BR_SCRIPT_CALL SameLine(void*) { ImGui::SameLine(); }
        void BR_SCRIPT_CALL Separator(void*) { ImGui::Separator(); }
        void BR_SCRIPT_CALL PushId(void*, const char* id) { ImGui::PushID(OrEmpty(id)); }
        void BR_SCRIPT_CALL PopId(void*) { ImGui::PopID(); }
        void BR_SCRIPT_CALL BeginDisabled(void*, int32_t disabled) { ImGui::BeginDisabled(disabled != 0); }
        void BR_SCRIPT_CALL EndDisabled(void*) { ImGui::EndDisabled(); }
        void BR_SCRIPT_CALL PlotLines(void*, const char* label, const float* values, int32_t count, float minimum, float maximum, float height)
        {
            if (!values || count <= 0) return;
            ImGui::PlotLines(OrEmpty(label), values, count, 0, nullptr, minimum, maximum, ImVec2(0.0f, (std::max)(height, 0.0f)));
        }
        void BR_SCRIPT_CALL DrawLine(void*, float x0, float y0, float x1, float y1, uint32_t color, float thickness)
        {
            ImGui::GetForegroundDrawList()->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), color, (std::max)(thickness, 1.0f));
        }
        void BR_SCRIPT_CALL DrawCircle(void*, float x, float y, float radius, uint32_t color, float thickness)
        {
            if (thickness <= 0.0f) ImGui::GetForegroundDrawList()->AddCircleFilled(ImVec2(x, y), radius, color);
            else ImGui::GetForegroundDrawList()->AddCircle(ImVec2(x, y), radius, color, 0, thickness);
        }
        void BR_SCRIPT_CALL DrawOverlayText(void*, float x, float y, uint32_t color, const char* text)
        {
            ImGui::GetForegroundDrawList()->AddText(ImVec2(x, y), color, OrEmpty(text));
        }
        void BR_SCRIPT_CALL GetIo(void*, BRScriptGuiIo* out)
        {
            if (!out) return;
            *out = {};
            if (!ImGui::GetCurrentContext()) return;
            const ImGuiIO& io = ImGui::GetIO();
            out->displayWidth = io.DisplaySize.x;
            out->displayHeight = io.DisplaySize.y;
            out->mouseX = io.MousePos.x;
            out->mouseY = io.MousePos.y;
            out->mouseDeltaX = io.MouseDelta.x;
            out->mouseDeltaY = io.MouseDelta.y;
            out->mouseWheel = io.MouseWheel;
            out->deltaSeconds = io.DeltaTime;
            for (int button = 0; button < 5; ++button) {
                if (io.MouseDown[button]) out->mouseDown |= 1u << button;
                if (io.MouseClicked[button]) out->mouseClicked |= 1u << button;
                if (io.MouseReleased[button]) out->mouseReleased |= 1u << button;
            }
            if (io.KeyCtrl) out->modifiers |= BR_GUI_MOD_CTRL;
            if (io.KeyShift) out->modifiers |= BR_GUI_MOD_SHIFT;
            if (io.KeyAlt) out->modifiers |= BR_GUI_MOD_ALT;
            out->wantCaptureMouse = io.WantCaptureMouse ? 1 : 0;
            out->wantCaptureKeyboard = io.WantCaptureKeyboard ? 1 : 0;
        }

        // Windows virtual-key codes (WinUser.h) to ImGui keys; ImGuiKey_None for the rest.
        ImGuiKey KeyOf(int32_t vk)
        {
            if (vk >= 'A' && vk <= 'Z') return static_cast<ImGuiKey>(ImGuiKey_A + (vk - 'A'));
            if (vk >= '0' && vk <= '9') return static_cast<ImGuiKey>(ImGuiKey_0 + (vk - '0'));
            if (vk >= 0x70 && vk <= 0x7B) return static_cast<ImGuiKey>(ImGuiKey_F1 + (vk - 0x70));   // VK_F1..VK_F12
            switch (vk) {
            case 0x08: return ImGuiKey_Backspace;
            case 0x09: return ImGuiKey_Tab;
            case 0x0D: return ImGuiKey_Enter;
            case 0x1B: return ImGuiKey_Escape;
            case 0x20: return ImGuiKey_Space;
            case 0x21: return ImGuiKey_PageUp;
            case 0x22: return ImGuiKey_PageDown;
            case 0x23: return ImGuiKey_End;
            case 0x24: return ImGuiKey_Home;
            case 0x25: return ImGuiKey_LeftArrow;
            case 0x26: return ImGuiKey_UpArrow;
            case 0x27: return ImGuiKey_RightArrow;
            case 0x28: return ImGuiKey_DownArrow;
            case 0x2D: return ImGuiKey_Insert;
            case 0x2E: return ImGuiKey_Delete;
            default: return ImGuiKey_None;
            }
        }
        int32_t BR_SCRIPT_CALL KeyState(void*, int32_t virtualKey)
        {
            if (!ImGui::GetCurrentContext()) return 0;
            const ImGuiIO& io = ImGui::GetIO();
            // VK_SHIFT, VK_CONTROL, VK_MENU: either side, held only.
            if (virtualKey == 0x10) return io.KeyShift ? BR_GUI_KEY_DOWN : 0;
            if (virtualKey == 0x11) return io.KeyCtrl ? BR_GUI_KEY_DOWN : 0;
            if (virtualKey == 0x12) return io.KeyAlt ? BR_GUI_KEY_DOWN : 0;
            const ImGuiKey key = KeyOf(virtualKey);
            if (key == ImGuiKey_None) return 0;
            int32_t state = 0;
            if (ImGui::IsKeyDown(key)) state |= BR_GUI_KEY_DOWN;
            if (ImGui::IsKeyPressed(key, false)) state |= BR_GUI_KEY_PRESSED;
            return state;
        }

        BRScriptGuiV1 MakeTable()
        {
            BRScriptGuiV1 table{};
            table.structSize = sizeof(BRScriptGuiV1);
            table.version = BR_SCRIPT_GUI_VERSION;
            table.context = nullptr;
            table.begin_window = &BeginWindow;
            table.end_window = &EndWindow;
            table.text = &TextLine;
            table.text_colored = &TextColored;
            table.button = &Button;
            table.checkbox = &Checkbox;
            table.slider_float = &SliderFloat;
            table.slider_int = &SliderInt;
            table.drag_float3 = &DragFloat3;
            table.input_text = &InputText;
            table.combo = &Combo;
            table.collapsing_header = &CollapsingHeader;
            table.tree_node = &TreeNode;
            table.tree_pop = &TreePop;
            table.selectable = &Selectable;
            table.same_line = &SameLine;
            table.separator = &Separator;
            table.push_id = &PushId;
            table.pop_id = &PopId;
            table.begin_disabled = &BeginDisabled;
            table.end_disabled = &EndDisabled;
            table.plot_lines = &PlotLines;
            table.draw_line = &DrawLine;
            table.draw_circle = &DrawCircle;
            table.draw_text = &DrawOverlayText;
            table.get_io = &GetIo;
            table.key_state = &KeyState;
            return table;
        }

    } // namespace

    const BRScriptGuiV1& ImGuiScriptGuiTable()
    {
        static const BRScriptGuiV1 table = MakeTable();
        return table;
    }

} // namespace br::scripting
