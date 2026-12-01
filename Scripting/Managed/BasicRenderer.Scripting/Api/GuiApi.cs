using System;
using System.Collections.Generic;
using BasicRenderer.Scripting.Interop;

namespace BasicRenderer.Scripting;

/// <summary>
/// Menus: a scenario's own ImGui windows, drawn in the host's UI frame. Register a callback with <see cref="Add"/>; the
/// host calls it once per UI frame while the scenario runs, and inside it the widget methods draw (immediate mode: call
/// them every frame the widget should show, and act on their return values).
/// </summary>
/// <remarks>
/// Callbacks run on the host's main thread, inside the renderer's update, after that frame's scene writes were applied:
/// what they write to entities lands next frame; commands run at once. They must not block or await. A callback that
/// throws fails the scenario. Containers (<see cref="Window"/>, <see cref="TreeNode"/>, <see cref="Id"/>,
/// <see cref="Disabled"/>) take the contents as a delegate and always close what they open. <see cref="Input"/> and the
/// key queries work at any time; widgets throw outside a callback.
/// </remarks>
public sealed class GuiApi
{
    private readonly List<Action> _callbacks = new();
    private bool _drawing;

    internal GuiApi() { }

    /// <summary>Whether the host draws menus. Without one, callbacks are kept but never called and Input is all zero.</summary>
    public bool IsAvailable => Native.Host?.Gui != null;

    /// <summary>Calls <paramref name="draw"/> once per UI frame until the scenario ends or the result is disposed.</summary>
    public IDisposable Add(Action draw)
    {
        ArgumentNullException.ThrowIfNull(draw);
        _callbacks.Add(draw);
        return new Registration(this, draw);
    }

    /// <summary>Runs every callback once; the host's UI frame (ScenarioRunner.DrawGui).</summary>
    internal void Draw()
    {
        if (_callbacks.Count == 0 || Native.Host?.Gui == null) return;
        _drawing = true;
        try {
            foreach (var callback in _callbacks.ToArray()) callback();
        } finally {
            _drawing = false;
        }
    }

    internal void Clear() => _callbacks.Clear();

    private IGuiHost Host
    {
        get
        {
            if (!_drawing) throw new InvalidOperationException("gui widgets are drawn only inside a ctx.Gui.Add callback");
            return Native.Api.Gui!;
        }
    }

    // --- Containers ---------------------------------------------------------------------------------------------

    /// <summary>
    /// A window. <paramref name="body"/> runs when it is not collapsed. <paramref name="placement"/> (pixels: x, y, width,
    /// height; width and height 0 to size automatically) applies the first time a window of this title is ever shown.
    /// </summary>
    public void Window(string title, Action body, GuiWindowFlags flags = GuiWindowFlags.None, (float X, float Y, float Width, float Height)? placement = null)
    {
        var host = Host;
        try {
            if (host.BeginWindow(title, (int)flags, placement)) body();
        } finally {
            host.EndWindow();
        }
    }

    /// <summary>A tree node; <paramref name="body"/> runs while it is open. Returns whether it is open.</summary>
    public bool TreeNode(string label, Action body)
    {
        var host = Host;
        if (!host.TreeNode(label)) return false;
        try {
            body();
        } finally {
            host.TreePop();
        }
        return true;
    }

    /// <summary>A header that hides what follows while closed: <c>if (gui.CollapsingHeader("Advanced")) { ... }</c>.</summary>
    public bool CollapsingHeader(string label, bool defaultOpen = false) => Host.CollapsingHeader(label, defaultOpen);

    /// <summary>Scopes widget identities, so widgets with equal labels (one per list row) stay apart.</summary>
    public void Id(string id, Action body)
    {
        var host = Host;
        host.PushId(id);
        try {
            body();
        } finally {
            host.PopId();
        }
    }

    /// <summary>Greys out and disables the widgets in <paramref name="body"/> when <paramref name="disabled"/>.</summary>
    public void Disabled(bool disabled, Action body)
    {
        var host = Host;
        host.BeginDisabled(disabled);
        try {
            body();
        } finally {
            host.EndDisabled();
        }
    }

    // --- Widgets ------------------------------------------------------------------------------------------------

    public void Text(string text) => Host.Text(text);

    public void Text(GuiColor color, string text) => Host.TextColored(color.Packed, text);

    /// <summary>True on the frame it was clicked.</summary>
    public bool Button(string label) => Host.Button(label);

    /// <summary>The value widgets show <paramref name="value"/>, write the user's change back, and return true when it changed.</summary>
    public bool Checkbox(string label, ref bool value) => Host.Checkbox(label, ref value);

    /// <summary><paramref name="format"/> is a printf format ("%.2f m"); <paramref name="logarithmic"/> for ranges over decades.</summary>
    public bool SliderFloat(string label, ref float value, float minimum, float maximum, string format = "%.3f", bool logarithmic = false) =>
        Host.SliderFloat(label, ref value, minimum, maximum, format, logarithmic);

    public bool SliderInt(string label, ref int value, int minimum, int maximum) => Host.SliderInt(label, ref value, minimum, maximum);

    /// <summary>Three fields dragged with the mouse (or typed after a double-click); <paramref name="speed"/> per pixel.</summary>
    public bool DragVec3(string label, ref Vec3 value, float speed = 0.01f) => Host.DragFloat3(label, ref value, speed);

    /// <summary>A one-line text field holding up to <paramref name="capacity"/> UTF-8 bytes.</summary>
    public bool InputText(string label, ref string value, int capacity = 256) => Host.InputText(label, ref value, capacity);

    /// <summary>A drop-down list; <paramref name="current"/> is the chosen index.</summary>
    public bool Combo(string label, ref int current, IReadOnlyList<string> items) => Host.Combo(label, ref current, items);

    /// <summary>A row that can be selected; true on the frame it was clicked.</summary>
    public bool Selectable(string label, bool selected) => Host.Selectable(label, selected);

    /// <summary>Puts the next widget on the same line as the last one.</summary>
    public void SameLine() => Host.SameLine();

    public void Separator() => Host.Separator();

    /// <summary>A line graph of <paramref name="values"/> between <paramref name="minimum"/> and <paramref name="maximum"/>.</summary>
    public void PlotLines(string label, ReadOnlySpan<float> values, float minimum, float maximum, float height = 40f) =>
        Host.PlotLines(label, values, minimum, maximum, height);

    // --- Overlay (over the scene and every window, in pixels) ---------------------------------------------------

    public void DrawLine(float x0, float y0, float x1, float y1, GuiColor color, float thickness = 1f) =>
        Host.DrawLine(x0, y0, x1, y1, color.Packed, thickness);

    /// <summary>A circle outline; <paramref name="thickness"/> 0 fills it.</summary>
    public void DrawCircle(float x, float y, float radius, GuiColor color, float thickness = 1f) =>
        Host.DrawCircle(x, y, radius, color.Packed, thickness);

    public void DrawText(float x, float y, GuiColor color, string text) => Host.DrawText(x, y, color.Packed, text);

    // --- Input --------------------------------------------------------------------------------------------------

    /// <summary>The mouse, modifiers and display as the UI sees them this frame (all zero without a host GUI).</summary>
    public GuiInput Input => Native.Host?.Gui is { } gui ? new GuiInput(gui.GetInput()) : default;

    /// <summary>Whether the key is held.</summary>
    public bool IsKeyDown(GuiKey key) => Native.Host?.Gui is { } gui && (gui.KeyState((int)key) & GuiAbi.KeyDown) != 0;

    /// <summary>Whether the key went down this UI frame (no auto-repeat).</summary>
    public bool IsKeyPressed(GuiKey key) => Native.Host?.Gui is { } gui && (gui.KeyState((int)key) & GuiAbi.KeyPressed) != 0;

    private sealed class Registration(GuiApi owner, Action draw) : IDisposable
    {
        public void Dispose() => owner._callbacks.Remove(draw);
    }
}

[Flags]
public enum GuiWindowFlags
{
    None = 0,
    AutoResize = GuiAbi.WindowAutoResize,
    NoCollapse = GuiAbi.WindowNoCollapse,
    NoMove = GuiAbi.WindowNoMove,
    NoTitleBar = GuiAbi.WindowNoTitle,
}

public enum GuiMouseButton
{
    Left = 0,
    Right = 1,
    Middle = 2,
}

/// <summary>Keys by their Windows virtual-key codes.</summary>
public enum GuiKey
{
    Backspace = 0x08, Tab = 0x09, Enter = 0x0D, Shift = 0x10, Ctrl = 0x11, Alt = 0x12, Escape = 0x1B, Space = 0x20,
    PageUp = 0x21, PageDown = 0x22, End = 0x23, Home = 0x24, Left = 0x25, Up = 0x26, Right = 0x27, Down = 0x28,
    Insert = 0x2D, Delete = 0x2E,
    D0 = 0x30, D1, D2, D3, D4, D5, D6, D7, D8, D9,
    A = 0x41, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    F1 = 0x70, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
}

/// <summary>An sRGB colour with alpha, 0 to 1 per channel.</summary>
public readonly struct GuiColor(float r, float g, float b, float a = 1f)
{
    public float R { get; } = r;
    public float G { get; } = g;
    public float B { get; } = b;
    public float A { get; } = a;

    public static readonly GuiColor White = new(1, 1, 1);
    public static readonly GuiColor Red = new(1, 0.25f, 0.25f);
    public static readonly GuiColor Green = new(0.3f, 1, 0.3f);
    public static readonly GuiColor Yellow = new(1, 0.9f, 0.2f);
    public static readonly GuiColor Cyan = new(0.3f, 0.9f, 1);

    /// <summary>ImGui's packing: 0xAABBGGRR.</summary>
    internal uint Packed
    {
        get
        {
            static uint Byte(float v) => (uint)Math.Clamp((int)MathF.Round(v * 255f), 0, 255);
            return Byte(R) | (Byte(G) << 8) | (Byte(B) << 16) | (Byte(A) << 24);
        }
    }
}

/// <summary>One UI frame's mouse, modifiers and display. Positions are pixels from the window's top-left.</summary>
public readonly struct GuiInput
{
    internal GuiInput(BRScriptGuiIo io)
    {
        DisplayWidth = io.DisplayWidth;
        DisplayHeight = io.DisplayHeight;
        MouseX = io.MouseX;
        MouseY = io.MouseY;
        MouseDeltaX = io.MouseDeltaX;
        MouseDeltaY = io.MouseDeltaY;
        MouseWheel = io.MouseWheel;
        DeltaSeconds = io.DeltaSeconds;
        _down = io.MouseDown;
        _clicked = io.MouseClicked;
        _released = io.MouseReleased;
        Ctrl = (io.Modifiers & 1) != 0;
        Shift = (io.Modifiers & 2) != 0;
        Alt = (io.Modifiers & 4) != 0;
        WantCaptureMouse = io.WantCaptureMouse != 0;
        WantCaptureKeyboard = io.WantCaptureKeyboard != 0;
    }

    private readonly uint _down, _clicked, _released;

    public float DisplayWidth { get; }
    public float DisplayHeight { get; }
    public float MouseX { get; }
    public float MouseY { get; }
    public float MouseDeltaX { get; }
    public float MouseDeltaY { get; }
    /// <summary>Wheel steps this frame, positive away from the user.</summary>
    public float MouseWheel { get; }
    public float DeltaSeconds { get; }
    public bool Ctrl { get; }
    public bool Shift { get; }
    public bool Alt { get; }
    /// <summary>The UI is using the mouse (over a window, or dragging a widget): leave it alone.</summary>
    public bool WantCaptureMouse { get; }
    /// <summary>A text field has the keyboard.</summary>
    public bool WantCaptureKeyboard { get; }
    /// <summary>Whether the mouse is inside the window.</summary>
    public bool HasMouse => MouseX > -1e6f && MouseY > -1e6f;

    public bool IsDown(GuiMouseButton button) => (_down & (1u << (int)button)) != 0;
    public bool Clicked(GuiMouseButton button) => (_clicked & (1u << (int)button)) != 0;
    public bool Released(GuiMouseButton button) => (_released & (1u << (int)button)) != 0;
}
