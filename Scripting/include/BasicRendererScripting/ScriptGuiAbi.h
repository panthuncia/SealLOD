/* The "gui" extension table (BRScriptApiV1::get_extension("gui", 1)): an immediate-mode subset of Dear ImGui that
 * scenarios use to draw menus (docs/scripting.md, "Menus"). A host that has ImGui hands it out through
 * ScriptHostOptions::extensions; ImGuiScriptGui.h implements it over the process's ImGui context.
 *
 * Rules, beyond those of ScriptAbi.h:
 *   - Widget entries (begin_window to plot_lines, draw_*) are called only from BRScriptRuntimeCallbacks::draw_gui, which
 *     the host calls between ImGui's NewFrame and Render. get_io and key_state may be called at any time on the host's
 *     main thread.
 *   - Every begin_window is matched by end_window (also when it returns 0), every tree_node that returned 1 by tree_pop,
 *     every push_id by pop_id and every begin_disabled by end_disabled. The managed runtime guarantees this.
 *   - Booleans are int32_t, 0 or 1. Colours are 0xAABBGGRR (red in the low byte). Positions are pixels from the top-left
 *     of the window's client area.
 *   - Append-only, like the tables in ScriptAbi.h: a new entry goes at the end and bumps BR_SCRIPT_GUI_VERSION.
 */
#ifndef BASICRENDERER_SCRIPTING_SCRIPT_GUI_ABI_H
#define BASICRENDERER_SCRIPTING_SCRIPT_GUI_ABI_H

#include "BasicRendererScripting/ScriptAbi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BR_SCRIPT_GUI_EXTENSION "gui"
#define BR_SCRIPT_GUI_VERSION 1u

/* begin_window flags. */
#define BR_GUI_WINDOW_AUTO_RESIZE 1
#define BR_GUI_WINDOW_NO_COLLAPSE 2
#define BR_GUI_WINDOW_NO_MOVE 4
#define BR_GUI_WINDOW_NO_TITLE 8

/* BRScriptGuiIo::modifiers. */
#define BR_GUI_MOD_CTRL 1
#define BR_GUI_MOD_SHIFT 2
#define BR_GUI_MOD_ALT 4

/* key_state result bits. */
#define BR_GUI_KEY_DOWN 1
#define BR_GUI_KEY_PRESSED 2   /* went down this ImGui frame (no auto-repeat) */

typedef struct BRScriptGuiIo {
    float displayWidth, displayHeight;
    float mouseX, mouseY;           /* very negative when the mouse is outside the window */
    float mouseDeltaX, mouseDeltaY;
    float mouseWheel;               /* this frame's wheel steps; positive away from the user */
    float deltaSeconds;             /* ImGui's frame time */
    uint32_t mouseDown;             /* bit b: button b held (0 left, 1 right, 2 middle) */
    uint32_t mouseClicked;          /* bit b: button b went down this ImGui frame */
    uint32_t mouseReleased;         /* bit b: button b went up this ImGui frame */
    uint32_t modifiers;             /* BR_GUI_MOD_* */
    int32_t wantCaptureMouse;       /* ImGui is using the mouse (over one of its windows, or dragging a widget) */
    int32_t wantCaptureKeyboard;    /* ImGui is using the keyboard (a text field has focus) */
} BRScriptGuiIo;

typedef struct BRScriptGuiV1 {
    uint32_t structSize;    /* sizeof(BRScriptGuiV1) as the host compiled it */
    uint32_t version;       /* BR_SCRIPT_GUI_VERSION as the host compiled it */
    void* context;          /* passed back as the first argument of every entry */

    /* --- version 1 --- */
    /* placement (x, y, width, height) applies the first time this window is ever shown; NULL leaves it to ImGui.
     * Returns whether the window's contents are visible (not collapsed). end_window always follows. */
    int32_t(BR_SCRIPT_CALL* begin_window)(void* context, const char* title, int32_t flags, const float* placement);
    void(BR_SCRIPT_CALL* end_window)(void* context);
    void(BR_SCRIPT_CALL* text)(void* context, const char* text);
    void(BR_SCRIPT_CALL* text_colored)(void* context, uint32_t color, const char* text);
    int32_t(BR_SCRIPT_CALL* button)(void* context, const char* label);
    /* The value widgets read and write *value and return 1 when the user changed it this frame. */
    int32_t(BR_SCRIPT_CALL* checkbox)(void* context, const char* label, int32_t* value);
    int32_t(BR_SCRIPT_CALL* slider_float)(void* context, const char* label, float* value, float minimum, float maximum, const char* format,
        int32_t logarithmic);
    int32_t(BR_SCRIPT_CALL* slider_int)(void* context, const char* label, int32_t* value, int32_t minimum, int32_t maximum);
    int32_t(BR_SCRIPT_CALL* drag_float3)(void* context, const char* label, float* xyz, float speed);
    /* buffer holds NUL-terminated UTF-8 and has room for capacity bytes. */
    int32_t(BR_SCRIPT_CALL* input_text)(void* context, const char* label, char* buffer, int32_t capacity);
    /* items: the labels, each NUL-terminated, the list ended by an empty one ("a\0b\0\0"). */
    int32_t(BR_SCRIPT_CALL* combo)(void* context, const char* label, int32_t* current, const char* items);
    int32_t(BR_SCRIPT_CALL* collapsing_header)(void* context, const char* label, int32_t defaultOpen);
    /* Returns 1 when open; then tree_pop follows. */
    int32_t(BR_SCRIPT_CALL* tree_node)(void* context, const char* label);
    void(BR_SCRIPT_CALL* tree_pop)(void* context);
    int32_t(BR_SCRIPT_CALL* selectable)(void* context, const char* label, int32_t selected);
    void(BR_SCRIPT_CALL* same_line)(void* context);
    void(BR_SCRIPT_CALL* separator)(void* context);
    void(BR_SCRIPT_CALL* push_id)(void* context, const char* id);
    void(BR_SCRIPT_CALL* pop_id)(void* context);
    void(BR_SCRIPT_CALL* begin_disabled)(void* context, int32_t disabled);
    void(BR_SCRIPT_CALL* end_disabled)(void* context);
    void(BR_SCRIPT_CALL* plot_lines)(void* context, const char* label, const float* values, int32_t count, float minimum, float maximum,
        float height);
    /* Drawn over the scene and every window (ImGui's foreground draw list). thickness <= 0 fills the circle. */
    void(BR_SCRIPT_CALL* draw_line)(void* context, float x0, float y0, float x1, float y1, uint32_t color, float thickness);
    void(BR_SCRIPT_CALL* draw_circle)(void* context, float x, float y, float radius, uint32_t color, float thickness);
    void(BR_SCRIPT_CALL* draw_text)(void* context, float x, float y, uint32_t color, const char* text);
    void(BR_SCRIPT_CALL* get_io)(void* context, BRScriptGuiIo* out);
    /* A Windows virtual-key code ('A'..'Z', '0'..'9', VK_F1.., arrows, VK_PRIOR/VK_NEXT, VK_HOME/VK_END, VK_INSERT,
     * VK_DELETE, VK_SPACE, VK_RETURN, VK_ESCAPE, VK_TAB, VK_BACK, VK_SHIFT, VK_CONTROL, VK_MENU): BR_GUI_KEY_* bits;
     * 0 for a key the table does not know. */
    int32_t(BR_SCRIPT_CALL* key_state)(void* context, int32_t virtualKey);
} BRScriptGuiV1;

#ifdef __cplusplus
}

/* The managed mirrors (Managed/BasicRenderer.Scripting/Interop/NativeAbi.cs) assume exactly these layouts. */
static_assert(sizeof(BRScriptGuiIo) == 56);
#if INTPTR_MAX == INT64_MAX
static_assert(sizeof(BRScriptGuiV1) == 16 + 27 * 8, "BRScriptGuiV1 is append-only: update the managed mirror");
#endif
#endif

#endif
