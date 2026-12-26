using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

namespace BasicRenderer.Scripting.Interop;

/// <summary>
/// What the API calls. <see cref="NativeHost"/> forwards to the native table; tests substitute a fake. Every method
/// throws <see cref="ScriptApiException"/> for a failing status.
/// </summary>
internal interface IHostApi
{
    void Log(NativeLogLevel level, string message);
    void ReportState(ScenarioState state, string? resultJson);
    void RequestExit(int exitCode);

    ulong InstantiateModel(string path, string name, in Transform transform);
    /// <summary>EntityStates.*; error is the failure for Failed.</summary>
    int GetEntityState(ulong handle, out string? error);
    void DestroyEntity(ulong handle);
    void SetTransform(ulong handle, in Transform transform);
    Transform GetTransform(ulong handle);
    void SetParent(ulong handle, ulong parent);
    /// <summary>False until the entity has been rendered.</summary>
    bool TryGetWorldMatrix(ulong handle, out System.Numerics.Matrix4x4 world);

    ulong GetCamera();
    void SetCameraProjection(float fovYRadians, float zNear, float zFar);
    BRCameraProjection GetCameraProjection();
    void SetCameraInputEnabled(bool enabled);
    void ResetCameraHistory();

    ulong CreateLight(in BRLightDesc desc, in Transform transform, string name);
    void SetLight(ulong handle, in BRLightDesc desc);
    BRLightDesc GetLight(ulong handle);

    void SetEnvironment(string name);
    SceneStatus GetSceneStatus();

    /// <summary>The value as bool, int, uint or float by type (SettingTypes.*).</summary>
    object GetSetting(string name, int type);
    void SetSetting(string name, int type, object value);

    string InvokeCommand(string requestJson);

    /// <summary>The host's "gui" extension (menus), or null when it has none.</summary>
    IGuiHost? Gui { get; }
}

/// <summary>
/// The "gui" extension (ScriptGuiAbi.h) as the API calls it. Widget methods are valid only while the host draws menus
/// (GuiApi enforces that); <see cref="GetInput"/> and <see cref="KeyState"/> at any time.
/// </summary>
internal interface IGuiHost
{
    bool BeginWindow(string title, int flags, (float X, float Y, float Width, float Height)? placement);
    void EndWindow();
    void Text(string text);
    void TextColored(uint color, string text);
    bool Button(string label);
    bool Checkbox(string label, ref bool value);
    bool SliderFloat(string label, ref float value, float minimum, float maximum, string format, bool logarithmic);
    bool SliderInt(string label, ref int value, int minimum, int maximum);
    bool DragFloat3(string label, ref Vec3 value, float speed);
    bool InputText(string label, ref string value, int capacity);
    bool Combo(string label, ref int current, IReadOnlyList<string> items);
    bool CollapsingHeader(string label, bool defaultOpen);
    bool TreeNode(string label);
    void TreePop();
    bool Selectable(string label, bool selected);
    void SameLine();
    void Separator();
    void PushId(string id);
    void PopId();
    void BeginDisabled(bool disabled);
    void EndDisabled();
    void PlotLines(string label, ReadOnlySpan<float> values, float minimum, float maximum, float height);
    void DrawLine(float x0, float y0, float x1, float y1, uint color, float thickness);
    void DrawCircle(float x, float y, float radius, uint color, float thickness);
    void DrawText(float x, float y, uint color, string text);
    BRScriptGuiIo GetInput();
    int KeyState(int virtualKey);
}

/// <summary>The host the runtime talks to: the native table once attached, nothing before (logging falls back to the console).</summary>
internal static class Native
{
    public static IHostApi? Host { get; set; }

    public static bool IsAttached => Host != null;

    public static IHostApi Api => Host ?? throw new InvalidOperationException("no script host is attached (scenario API used outside a run?)");

    /// <summary>Test hook: receives log lines when no host is attached.</summary>
    public static Action<NativeLogLevel, string>? DetachedLogSink { get; set; }

    public static void Log(NativeLogLevel level, string message)
    {
        if (Host != null) {
            Host.Log(level, message);
            return;
        }
        if (DetachedLogSink != null) DetachedLogSink(level, message);
        else Console.Error.WriteLine($"[script:{level.ToString().ToLowerInvariant()}] {message}");
    }

    public static void ReportState(ScenarioState state, string? resultJson) => Host?.ReportState(state, resultJson);

    public static void RequestExit(int exitCode) => Host?.RequestExit(exitCode);

    /// <summary>NUL-terminated UTF-8, for passing to native code under <c>fixed</c>.</summary>
    public static byte[] Utf8(string text)
    {
        var bytes = new byte[Encoding.UTF8.GetByteCount(text) + 1];
        Encoding.UTF8.GetBytes(text, 0, text.Length, bytes, 0);
        return bytes;
    }

    public static unsafe string? FromUtf8(byte* text) => text == null ? null : Marshal.PtrToStringUTF8((IntPtr)text);
}

/// <summary>The native API table behind <see cref="IHostApi"/>.</summary>
internal sealed unsafe class NativeHost : IHostApi
{
    private readonly BRScriptApiV1* _api;
    private void* Context => _api->Context;

    public NativeHost(BRScriptApiV1* api)
    {
        _api = api;
        BRScriptGuiV1* gui;
        fixed (byte* name = Native.Utf8(GuiAbi.ExtensionName)) {
            gui = (BRScriptGuiV1*)_api->GetExtension(Context, name, GuiAbi.Version);
        }
        if (gui != null && gui->Version >= GuiAbi.Version && gui->StructSize >= (uint)sizeof(BRScriptGuiV1)) Gui = new NativeGui(gui);
    }

    public IGuiHost? Gui { get; }

    private string LastError()
    {
        int length = _api->GetLastError(Context, null, 0);
        if (length <= 0) return string.Empty;
        var buffer = new byte[length + 1];
        fixed (byte* p = buffer) {
            _api->GetLastError(Context, p, buffer.Length);
        }
        return Encoding.UTF8.GetString(buffer, 0, length);
    }

    private void Check(int status, string operation)
    {
        if (status >= AbiConstants.Ok) return;
        throw new ScriptApiException(status, operation, LastError());
    }

    public void Log(NativeLogLevel level, string message)
    {
        fixed (byte* text = Native.Utf8(message)) {
            _api->Log(Context, (int)level, text);
        }
    }

    public void ReportState(ScenarioState state, string? resultJson)
    {
        fixed (byte* json = resultJson == null ? null : Native.Utf8(resultJson)) {
            _api->ReportState(Context, (int)state, json);
        }
    }

    public void RequestExit(int exitCode) => _api->RequestExit(Context, exitCode);

    public ulong InstantiateModel(string path, string name, in Transform transform)
    {
        ulong handle;
        fixed (byte* p = Native.Utf8(path))
        fixed (byte* n = Native.Utf8(name))
        fixed (Transform* t = &transform) {
            Check(_api->ModelInstantiate(Context, p, n, t, &handle), $"instantiating {path}");
        }
        return handle;
    }

    public int GetEntityState(ulong handle, out string? error)
    {
        int state;
        Check(_api->EntityGetState(Context, handle, &state), "entity_get_state");
        error = state == EntityStates.Failed ? LastError() : null;
        return state;
    }

    public void DestroyEntity(ulong handle) => Check(_api->EntityDestroy(Context, handle), "entity_destroy");

    public void SetTransform(ulong handle, in Transform transform)
    {
        fixed (Transform* t = &transform) {
            Check(_api->EntitySetTransform(Context, handle, t), "entity_set_transform");
        }
    }

    public Transform GetTransform(ulong handle)
    {
        Transform transform;
        Check(_api->EntityGetTransform(Context, handle, &transform), "entity_get_transform");
        return transform;
    }

    public void SetParent(ulong handle, ulong parent) => Check(_api->EntitySetParent(Context, handle, parent), "entity_set_parent");

    public bool TryGetWorldMatrix(ulong handle, out System.Numerics.Matrix4x4 world)
    {
        System.Numerics.Matrix4x4 matrix;
        int status = _api->EntityGetWorldMatrix(Context, handle, (float*)&matrix);
        if (status == AbiConstants.NotFound) {
            world = default;
            return false;
        }
        Check(status, "entity_get_world_matrix");
        world = matrix;
        return true;
    }

    public ulong GetCamera()
    {
        ulong handle;
        Check(_api->CameraGet(Context, &handle), "camera_get");
        return handle;
    }

    public void SetCameraProjection(float fovYRadians, float zNear, float zFar) =>
        Check(_api->CameraSetProjection(Context, fovYRadians, zNear, zFar), "camera_set_projection");

    public BRCameraProjection GetCameraProjection()
    {
        BRCameraProjection projection;
        Check(_api->CameraGetProjection(Context, &projection), "camera_get_projection");
        return projection;
    }

    public void SetCameraInputEnabled(bool enabled) => Check(_api->CameraSetInputEnabled(Context, enabled ? 1 : 0), "camera_set_input_enabled");

    public void ResetCameraHistory() => Check(_api->CameraResetHistory(Context), "camera_reset_history");

    public ulong CreateLight(in BRLightDesc desc, in Transform transform, string name)
    {
        ulong handle;
        fixed (BRLightDesc* d = &desc)
        fixed (Transform* t = &transform)
        fixed (byte* n = Native.Utf8(name)) {
            Check(_api->LightCreate(Context, d, t, n, &handle), "light_create");
        }
        return handle;
    }

    public void SetLight(ulong handle, in BRLightDesc desc)
    {
        fixed (BRLightDesc* d = &desc) {
            Check(_api->LightSet(Context, handle, d), "light_set");
        }
    }

    public BRLightDesc GetLight(ulong handle)
    {
        BRLightDesc desc;
        Check(_api->LightGet(Context, handle, &desc), "light_get");
        return desc;
    }

    public void SetEnvironment(string name)
    {
        fixed (byte* n = Native.Utf8(name)) {
            Check(_api->SceneSetEnvironment(Context, n), "scene_set_environment");
        }
    }

    public SceneStatus GetSceneStatus()
    {
        BRSceneStatus status;
        Check(_api->SceneGetStatus(Context, &status), "scene_get_status");
        return new SceneStatus(status.Frame, status.PendingWork, status.WorkloadSignature, status.PendingShaderCompiles, status.PendingModels);
    }

    public object GetSetting(string name, int type)
    {
        ulong storage = 0;   // large enough for every setting type
        fixed (byte* n = Native.Utf8(name)) {
            Check(_api->SettingGet(Context, n, type, &storage), $"reading setting '{name}'");
        }
        return type switch
        {
            SettingTypes.Bool => *(int*)&storage != 0,
            SettingTypes.Int32 => *(int*)&storage,
            SettingTypes.UInt32 or SettingTypes.UInt8 => *(uint*)&storage,
            SettingTypes.Float => *(float*)&storage,
            _ => throw new ArgumentOutOfRangeException(nameof(type)),
        };
    }

    public void SetSetting(string name, int type, object value)
    {
        ulong storage = 0;
        switch (type) {
        case SettingTypes.Bool: *(int*)&storage = Convert.ToBoolean(value) ? 1 : 0; break;
        case SettingTypes.Int32: *(int*)&storage = Convert.ToInt32(value); break;
        case SettingTypes.UInt32:
        case SettingTypes.UInt8: *(uint*)&storage = Convert.ToUInt32(value); break;
        case SettingTypes.Float: *(float*)&storage = Convert.ToSingle(value); break;
        default: throw new ArgumentOutOfRangeException(nameof(type));
        }
        fixed (byte* n = Native.Utf8(name)) {
            Check(_api->SettingSet(Context, n, type, &storage), $"setting '{name}'");
        }
    }

    public string InvokeCommand(string requestJson)
    {
        fixed (byte* r = Native.Utf8(requestJson)) {
            return Native.FromUtf8(_api->CommandInvoke(Context, r)) ?? "{\"ok\":false,\"error\":\"no reply\"}";
        }
    }
}


/// <summary>The host's "gui" table behind <see cref="IGuiHost"/>.</summary>
internal sealed unsafe class NativeGui(BRScriptGuiV1* gui) : IGuiHost
{
    private readonly BRScriptGuiV1* _gui = gui;
    private void* Context => _gui->Context;

    public bool BeginWindow(string title, int flags, (float X, float Y, float Width, float Height)? placement)
    {
        float* box = stackalloc float[4];
        if (placement is { } p) {
            box[0] = p.X;
            box[1] = p.Y;
            box[2] = p.Width;
            box[3] = p.Height;
        }
        fixed (byte* t = Native.Utf8(title)) {
            return _gui->BeginWindow(Context, t, flags, placement.HasValue ? box : null) != 0;
        }
    }

    public void EndWindow() => _gui->EndWindow(Context);

    public void Text(string text)
    {
        fixed (byte* t = Native.Utf8(text)) _gui->Text(Context, t);
    }

    public void TextColored(uint color, string text)
    {
        fixed (byte* t = Native.Utf8(text)) _gui->TextColored(Context, color, t);
    }

    public bool Button(string label)
    {
        fixed (byte* l = Native.Utf8(label)) return _gui->Button(Context, l) != 0;
    }

    public bool Checkbox(string label, ref bool value)
    {
        int v = value ? 1 : 0;
        bool changed;
        fixed (byte* l = Native.Utf8(label)) changed = _gui->Checkbox(Context, l, &v) != 0;
        value = v != 0;
        return changed;
    }

    public bool SliderFloat(string label, ref float value, float minimum, float maximum, string format, bool logarithmic)
    {
        float v = value;
        bool changed;
        fixed (byte* l = Native.Utf8(label))
        fixed (byte* f = Native.Utf8(format)) {
            changed = _gui->SliderFloat(Context, l, &v, minimum, maximum, f, logarithmic ? 1 : 0) != 0;
        }
        value = v;
        return changed;
    }

    public bool SliderInt(string label, ref int value, int minimum, int maximum)
    {
        int v = value;
        bool changed;
        fixed (byte* l = Native.Utf8(label)) changed = _gui->SliderInt(Context, l, &v, minimum, maximum) != 0;
        value = v;
        return changed;
    }

    public bool DragFloat3(string label, ref Vec3 value, float speed)
    {
        float* xyz = stackalloc float[3];
        xyz[0] = value.X;
        xyz[1] = value.Y;
        xyz[2] = value.Z;
        bool changed;
        fixed (byte* l = Native.Utf8(label)) changed = _gui->DragFloat3(Context, l, xyz, speed) != 0;
        value = new Vec3(xyz[0], xyz[1], xyz[2]);
        return changed;
    }

    public bool InputText(string label, ref string value, int capacity)
    {
        var buffer = new byte[Math.Max(capacity, Encoding.UTF8.GetByteCount(value) + 1)];
        Encoding.UTF8.GetBytes(value, 0, value.Length, buffer, 0);
        bool changed;
        fixed (byte* l = Native.Utf8(label))
        fixed (byte* b = buffer) {
            changed = _gui->InputText(Context, l, b, buffer.Length) != 0;
            if (changed) value = Native.FromUtf8(b) ?? "";
        }
        return changed;
    }

    public bool Combo(string label, ref int current, IReadOnlyList<string> items)
    {
        var list = new StringBuilder();
        foreach (var item in items) list.Append(item).Append('\0');
        list.Append('\0');
        int c = current;
        bool changed;
        fixed (byte* l = Native.Utf8(label))
        fixed (byte* i = Native.Utf8(list.ToString())) {
            changed = _gui->Combo(Context, l, &c, i) != 0;
        }
        current = c;
        return changed;
    }

    public bool CollapsingHeader(string label, bool defaultOpen)
    {
        fixed (byte* l = Native.Utf8(label)) return _gui->CollapsingHeader(Context, l, defaultOpen ? 1 : 0) != 0;
    }

    public bool TreeNode(string label)
    {
        fixed (byte* l = Native.Utf8(label)) return _gui->TreeNode(Context, l) != 0;
    }

    public void TreePop() => _gui->TreePop(Context);

    public bool Selectable(string label, bool selected)
    {
        fixed (byte* l = Native.Utf8(label)) return _gui->Selectable(Context, l, selected ? 1 : 0) != 0;
    }

    public void SameLine() => _gui->SameLine(Context);

    public void Separator() => _gui->Separator(Context);

    public void PushId(string id)
    {
        fixed (byte* i = Native.Utf8(id)) _gui->PushId(Context, i);
    }

    public void PopId() => _gui->PopId(Context);

    public void BeginDisabled(bool disabled) => _gui->BeginDisabled(Context, disabled ? 1 : 0);

    public void EndDisabled() => _gui->EndDisabled(Context);

    public void PlotLines(string label, ReadOnlySpan<float> values, float minimum, float maximum, float height)
    {
        fixed (byte* l = Native.Utf8(label))
        fixed (float* v = values) {
            _gui->PlotLines(Context, l, v, values.Length, minimum, maximum, height);
        }
    }

    public void DrawLine(float x0, float y0, float x1, float y1, uint color, float thickness) =>
        _gui->DrawLine(Context, x0, y0, x1, y1, color, thickness);

    public void DrawCircle(float x, float y, float radius, uint color, float thickness) =>
        _gui->DrawCircle(Context, x, y, radius, color, thickness);

    public void DrawText(float x, float y, uint color, string text)
    {
        fixed (byte* t = Native.Utf8(text)) _gui->DrawText(Context, x, y, color, t);
    }

    public BRScriptGuiIo GetInput()
    {
        BRScriptGuiIo io;
        _gui->GetIo(Context, &io);
        return io;
    }

    public int KeyState(int virtualKey) => _gui->KeyState(Context, virtualKey);
}
