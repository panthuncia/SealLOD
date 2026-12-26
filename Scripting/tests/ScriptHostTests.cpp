// End-to-end test of the native host: loads CoreCLR through hostfxr, hands the managed runtime the ABI table, and runs
// real scenarios by ticking, against a fake ScriptBackend (no renderer, no device).
// Usage: ScriptHostTests <managed runtime dir> <scenarios dir> <fixtures dir>

#include "BasicRendererScripting/ScriptAbi.h"
#include "BasicRendererScripting/ScriptBackend.h"
#include "BasicRendererScripting/ScriptGuiAbi.h"
#include "BasicRendererScripting/ScriptHost.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

    int g_failures = 0;

    void Expect(bool condition, const std::string& message)
    {
        if (!condition) {
            ++g_failures;
            std::printf("FAIL  %s\n", message.c_str());
        }
    }

    // Predictable answers for every scene entry, checked by fixtures/ApiRoundTrip.cs.
    class FakeBackend final : public br::scripting::ScriptBackend {
    public:
        struct Entity {
            BRTransform transform{};
            BRScriptHandle parent = 0;
            bool light = false;
            BRLightDesc desc{};
        };

        std::map<BRScriptHandle, Entity> entities;
        BRScriptHandle next = 0x100000001ull;
        BRScriptHandle camera = 0;
        BRCameraProjection projection{ 1.0f, 1.5f, 0.1f, 1000.0f };
        bool inputEnabled = true;
        int historyResets = 0;
        std::string environment;
        std::map<std::string, std::pair<int32_t, uint64_t>> settings{ { "flag", { BR_SCRIPT_SETTING_BOOL, 0 } },
            { "scale", { BR_SCRIPT_SETTING_FLOAT, 0 } }, { "count", { BR_SCRIPT_SETTING_UINT32, 0 } } };
        int starting = 0;
        int finished = 0;

        void OnScenarioStarting() override
        {
            ++starting;
            entities.clear();
            camera = 0;
        }
        void OnScenarioFinished() override
        {
            ++finished;
            inputEnabled = true;
        }

        BRScriptStatus InstantiateModel(std::string_view path, std::string_view, const BRTransform& transform, BRScriptHandle& out) override
        {
            if (!std::filesystem::exists(std::filesystem::path(std::u8string(path.begin(), path.end())))) {
                return br::scripting::SetScriptError(BR_SCRIPT_E_NOT_FOUND, "model not found: " + std::string(path));
            }
            out = next++;
            entities[out].transform = transform;
            return BR_SCRIPT_OK;
        }
        Entity* Find(BRScriptHandle handle)
        {
            const auto found = entities.find(handle);
            return found == entities.end() ? nullptr : &found->second;
        }
        BRScriptStatus Stale() { return br::scripting::SetScriptError(BR_SCRIPT_E_STALE_HANDLE, "stale"); }
        BRScriptStatus GetEntityState(BRScriptHandle handle, int32_t& state) override
        {
            if (!Find(handle)) return Stale();
            state = BR_SCRIPT_ENTITY_READY;
            return BR_SCRIPT_OK;
        }
        BRScriptStatus DestroyEntity(BRScriptHandle handle) override { return entities.erase(handle) ? BR_SCRIPT_OK : Stale(); }
        BRScriptStatus SetTransform(BRScriptHandle handle, const BRTransform& t) override
        {
            if (auto* e = Find(handle)) {
                e->transform = t;
                return BR_SCRIPT_OK;
            }
            return Stale();
        }
        BRScriptStatus GetTransform(BRScriptHandle handle, BRTransform& t) override
        {
            if (auto* e = Find(handle)) {
                t = e->transform;
                return BR_SCRIPT_OK;
            }
            return Stale();
        }
        BRScriptStatus SetParent(BRScriptHandle handle, BRScriptHandle parent) override
        {
            if (auto* e = Find(handle)) {
                e->parent = parent;
                return BR_SCRIPT_OK;
            }
            return Stale();
        }
        BRScriptStatus GetWorldMatrix(BRScriptHandle handle, float* out) override
        {
            auto* e = Find(handle);
            if (!e) return Stale();
            const float identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, e->transform.position.x, e->transform.position.y, e->transform.position.z, 1 };
            std::memcpy(out, identity, sizeof(identity));
            return BR_SCRIPT_OK;
        }
        BRScriptStatus GetCamera(BRScriptHandle& out) override
        {
            if (!camera) {
                camera = next++;
                entities[camera].transform.rotation.w = 1;
            }
            out = camera;
            return BR_SCRIPT_OK;
        }
        BRScriptStatus SetCameraProjection(float fov, float zNear, float zFar) override
        {
            if (fov > 0) projection.fovYRadians = fov;
            if (zNear > 0) projection.zNear = zNear;
            if (zFar > 0) projection.zFar = zFar;
            return BR_SCRIPT_OK;
        }
        BRScriptStatus GetCameraProjection(BRCameraProjection& out) override
        {
            out = projection;
            return BR_SCRIPT_OK;
        }
        BRScriptStatus SetCameraInputEnabled(bool enabled) override
        {
            inputEnabled = enabled;
            return BR_SCRIPT_OK;
        }
        BRScriptStatus ResetCameraHistory() override
        {
            ++historyResets;
            return BR_SCRIPT_OK;
        }
        BRScriptStatus CreateLight(const BRLightDesc& desc, const BRTransform& t, std::string_view, BRScriptHandle& out) override
        {
            out = next++;
            auto& e = entities[out];
            e.transform = t;
            e.light = true;
            e.desc = desc;
            return BR_SCRIPT_OK;
        }
        BRScriptStatus SetLight(BRScriptHandle handle, const BRLightDesc& desc) override
        {
            auto* e = Find(handle);
            if (!e || !e->light) return Stale();
            const auto type = e->desc.type;
            e->desc = desc;
            e->desc.type = type;
            return BR_SCRIPT_OK;
        }
        BRScriptStatus GetLight(BRScriptHandle handle, BRLightDesc& out) override
        {
            auto* e = Find(handle);
            if (!e || !e->light) return Stale();
            out = e->desc;
            return BR_SCRIPT_OK;
        }
        BRScriptStatus SetEnvironment(std::string_view name) override
        {
            environment = name;
            return BR_SCRIPT_OK;
        }
        BRScriptStatus GetSceneStatus(BRSceneStatus& out) override
        {
            out = { 1234, 5, 0xABCDEF, 6, 7 };
            return BR_SCRIPT_OK;
        }
        BRScriptStatus GetSetting(std::string_view name, int32_t type, void* out) override
        {
            const auto found = settings.find(std::string(name));
            if (found == settings.end()) return br::scripting::SetScriptError(BR_SCRIPT_E_NOT_FOUND, "no setting");
            if (found->second.first != type) return br::scripting::SetScriptError(BR_SCRIPT_E_TYPE_MISMATCH, "wrong type");
            std::memcpy(out, &found->second.second, 4);
            return BR_SCRIPT_OK;
        }
        BRScriptStatus SetSetting(std::string_view name, int32_t type, const void* value) override
        {
            const auto found = settings.find(std::string(name));
            if (found == settings.end()) return br::scripting::SetScriptError(BR_SCRIPT_E_NOT_FOUND, "no setting");
            if (found->second.first != type) return br::scripting::SetScriptError(BR_SCRIPT_E_TYPE_MISMATCH, "wrong type");
            found->second.second = 0;
            std::memcpy(&found->second.second, value, 4);
            return BR_SCRIPT_OK;
        }
        std::string InvokeCommand(std::string_view request) override
        {
            return std::string(R"({"ok":true,"request":)") + std::string(request) + "}";
        }
    };

    // The "gui" extension for fixtures/GuiRoundTrip.cs: records what is drawn and answers predictably.
    struct FakeGui {
        std::vector<std::string> calls;
        int depth = 0;
        float placement[4] = {};
        uint32_t circleColor = 0;

        static FakeGui& Of(void* context) { return *static_cast<FakeGui*>(context); }
        static int32_t BR_SCRIPT_CALL BeginWindow(void* c, const char* title, int32_t flags, const float* place)
        {
            auto& g = Of(c);
            g.calls.push_back(std::string("window ") + title + " " + std::to_string(flags));
            if (place) std::memcpy(g.placement, place, sizeof(g.placement));
            ++g.depth;
            return 1;
        }
        static void BR_SCRIPT_CALL EndWindow(void* c) { --Of(c).depth; }
        static void BR_SCRIPT_CALL Text(void* c, const char* text) { Of(c).calls.push_back(std::string("text ") + text); }
        static void BR_SCRIPT_CALL TextColored(void* c, uint32_t, const char* text) { Text(c, text); }
        static int32_t BR_SCRIPT_CALL Button(void*, const char* label) { return std::string(label) == "Press" ? 1 : 0; }
        static int32_t BR_SCRIPT_CALL Checkbox(void*, const char*, int32_t* value) { *value = 1; return 1; }
        static int32_t BR_SCRIPT_CALL SliderFloat(void* c, const char*, float* value, float, float, const char* format, int32_t)
        {
            Of(c).calls.push_back(std::string("format ") + format);
            *value = 0.75f;
            return 1;
        }
        static int32_t BR_SCRIPT_CALL SliderInt(void*, const char*, int32_t*, int32_t, int32_t) { return 0; }
        static int32_t BR_SCRIPT_CALL DragFloat3(void*, const char*, float* xyz, float)
        {
            if (xyz[0] == 1.0f) for (int i = 0; i < 3; ++i) xyz[i] += 1.0f;
            return 1;
        }
        static int32_t BR_SCRIPT_CALL InputText(void*, const char*, char* buffer, int32_t capacity)
        {
            if (std::string(buffer) == "abc" && capacity > 4) std::strcat(buffer, "!");
            return 1;
        }
        static int32_t BR_SCRIPT_CALL Combo(void*, const char*, int32_t* current, const char* items)
        {
            // "a\0b\0c\0\0"
            if (std::memcmp(items, "a\0b\0c\0\0", 7) == 0) *current = 2;
            return 1;
        }
        static int32_t BR_SCRIPT_CALL CollapsingHeader(void*, const char*, int32_t open) { return open; }
        static int32_t BR_SCRIPT_CALL TreeNode(void* c, const char*) { ++Of(c).depth; return 1; }
        static void BR_SCRIPT_CALL TreePop(void* c) { --Of(c).depth; }
        static int32_t BR_SCRIPT_CALL Selectable(void*, const char*, int32_t) { return 0; }
        static void BR_SCRIPT_CALL Nothing(void*) {}
        static void BR_SCRIPT_CALL PushId(void* c, const char*) { ++Of(c).depth; }
        static void BR_SCRIPT_CALL PopId(void* c) { --Of(c).depth; }
        static void BR_SCRIPT_CALL BeginDisabled(void* c, int32_t) { ++Of(c).depth; }
        static void BR_SCRIPT_CALL EndDisabled(void* c) { --Of(c).depth; }
        static void BR_SCRIPT_CALL PlotLines(void*, const char*, const float*, int32_t, float, float, float) {}
        static void BR_SCRIPT_CALL DrawLine(void*, float, float, float, float, uint32_t, float) {}
        static void BR_SCRIPT_CALL DrawCircle(void* c, float, float, float, uint32_t color, float) { Of(c).circleColor = color; }
        static void BR_SCRIPT_CALL DrawText(void*, float, float, uint32_t, const char*) {}
        static void BR_SCRIPT_CALL GetIo(void*, BRScriptGuiIo* out)
        {
            *out = {};
            out->displayWidth = 800;
            out->displayHeight = 600;
            out->mouseX = 10.5f;
            out->mouseWheel = -1;
            out->mouseDown = 2;
            out->mouseClicked = 4;
            out->modifiers = BR_GUI_MOD_SHIFT;
            out->wantCaptureMouse = 1;
        }
        static int32_t BR_SCRIPT_CALL KeyState(void*, int32_t key) { return key == 'Q' ? (BR_GUI_KEY_DOWN | BR_GUI_KEY_PRESSED) : 0; }

        BRScriptGuiV1 Table()
        {
            BRScriptGuiV1 t{};
            t.structSize = sizeof(t);
            t.version = BR_SCRIPT_GUI_VERSION;
            t.context = this;
            t.begin_window = &BeginWindow;
            t.end_window = &EndWindow;
            t.text = &Text;
            t.text_colored = &TextColored;
            t.button = &Button;
            t.checkbox = &Checkbox;
            t.slider_float = &SliderFloat;
            t.slider_int = &SliderInt;
            t.drag_float3 = &DragFloat3;
            t.input_text = &InputText;
            t.combo = &Combo;
            t.collapsing_header = &CollapsingHeader;
            t.tree_node = &TreeNode;
            t.tree_pop = &TreePop;
            t.selectable = &Selectable;
            t.same_line = &Nothing;
            t.separator = &Nothing;
            t.push_id = &PushId;
            t.pop_id = &PopId;
            t.begin_disabled = &BeginDisabled;
            t.end_disabled = &EndDisabled;
            t.plot_lines = &PlotLines;
            t.draw_line = &DrawLine;
            t.draw_circle = &DrawCircle;
            t.draw_text = &DrawText;
            t.get_io = &GetIo;
            t.key_state = &KeyState;
            return t;
        }
    };

    br::scripting::ScenarioState RunToEnd(br::scripting::ScriptHost& host, const std::filesystem::path& source, std::string_view scenario = {})
    {
        std::string error;
        if (!host.RunScenario(source, scenario, error)) {
            Expect(false, "RunScenario(" + source.string() + "): " + error);
            return host.State();
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        uint64_t frame = 0;
        while (!br::scripting::IsTerminal(host.State()) && std::chrono::steady_clock::now() < deadline) {
            host.Tick(frame++, 1.0 / 60.0);
            if (host.State() == br::scripting::ScenarioState::Compiling) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        Expect(br::scripting::IsTerminal(host.State()), source.string() + " did not finish within 60 s");
        return host.State();
    }

} // namespace

int main(int argc, char** argv)
{
    if (argc < 4) {
        std::fprintf(stderr, "usage: ScriptHostTests <managed runtime dir> <scenarios dir> <fixtures dir>\n");
        return 100;
    }
    const std::filesystem::path runtimeDir = argv[1];
    const std::filesystem::path scenarios = argv[2];
    const std::filesystem::path fixtures = argv[3];

    std::string logs;
    auto makeOptions = [&]() {
        br::scripting::ScriptHostOptions options;
        options.runtimeDirectory = runtimeDir;
        options.logSink = [&](br::scripting::LogLevel, std::string_view line) {
            logs.append(line);
            logs.push_back('\n');
        };
        return options;
    };

    auto options = makeOptions();
    auto backend = std::make_unique<FakeBackend>();
    FakeBackend& fake = *backend;
    options.backend = std::move(backend);
    bool failNext = false;
    options.failureProbe = [&]() -> std::optional<std::string> {
        if (!failNext) return std::nullopt;
        failNext = false;
        return "probe failure";
    };

    FakeGui fakeGui;
    const BRScriptGuiV1 guiTable = fakeGui.Table();
    options.extensions = [&](std::string_view name, uint32_t version) -> const void* {
        return name == BR_SCRIPT_GUI_EXTENSION && version <= BR_SCRIPT_GUI_VERSION ? &guiTable : nullptr;
    };

    std::string error;
    auto host = br::scripting::ScriptHost::Create(std::move(options), error);
    if (!host) {
        std::printf("FAIL  ScriptHost::Create: %s\n", error.c_str());
        return 1;
    }
    Expect(logs.find("scripting runtime ready") != std::string::npos, "the runtime did not log its handshake");
    {
        std::string second;
        Expect(br::scripting::ScriptHost::Create(makeOptions(), second) == nullptr, "a second live ScriptHost was allowed");
    }

    using br::scripting::ScenarioState;
    const auto hello = RunToEnd(*host, scenarios / "Hello.cs");
    Expect(hello == ScenarioState::Passed, std::string("Hello.cs: ") + br::scripting::ToString(hello) + "\n" + host->ResultJson());
    Expect(host->ResultJson().find("\"status\": \"passed\"") != std::string::npos, "Hello.cs result document");
    Expect(logs.find("hello from C#") != std::string::npos, "the scenario's log line did not reach the host");
    Expect(fake.starting == 1 && fake.finished == 1, "the backend heard the scenario start and finish");

    const auto roundTrip = RunToEnd(*host, fixtures / "ApiRoundTrip.cs");
    Expect(roundTrip == ScenarioState::Passed, std::string("ApiRoundTrip.cs: ") + br::scripting::ToString(roundTrip) + "\n" + host->ResultJson());
    Expect(fake.environment == "sky", "scene_set_environment reached the backend");
    Expect(fake.inputEnabled, "camera input is restored when the scenario finishes");
    Expect(fake.historyResets == 1, "the script's camera cut reached the backend once");

    // Menus: the runtime finds the "gui" extension and draws through it once per DrawGui while the scenario runs.
    {
        if (host->RunScenario(fixtures / "GuiRoundTrip.cs", {}, error)) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            uint64_t frame = 0;
            while (!br::scripting::IsTerminal(host->State()) && std::chrono::steady_clock::now() < deadline) {
                host->Tick(frame++, 1.0 / 60.0);
                host->DrawGui();
                if (host->State() == ScenarioState::Compiling) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            Expect(host->State() == ScenarioState::Passed, std::string("GuiRoundTrip.cs: ") + br::scripting::ToString(host->State()) + "\n" + host->ResultJson());
            const bool sawWindow = std::find(fakeGui.calls.begin(), fakeGui.calls.end(), "window Round trip " + std::to_string(BR_GUI_WINDOW_AUTO_RESIZE)) != fakeGui.calls.end();
            Expect(sawWindow, "begin_window got the title and flags");
            Expect(fakeGui.placement[0] == 10 && fakeGui.placement[1] == 20 && fakeGui.placement[2] == 300 && fakeGui.placement[3] == 400,
                "begin_window got the first-use placement");
            Expect(std::find(fakeGui.calls.begin(), fakeGui.calls.end(), "text h\xC3\xA9llo") != fakeGui.calls.end(), "text arrives as UTF-8");
            Expect(std::find(fakeGui.calls.begin(), fakeGui.calls.end(), "format %.2f") != fakeGui.calls.end(), "the slider format arrives");
            Expect(fakeGui.circleColor == 0xFF4040FFu, "colours are packed 0xAABBGGRR");
            Expect(fakeGui.depth == 0, "every scope the scenario opened was closed");
            const auto drawn = fakeGui.calls.size();
            host->DrawGui();
            Expect(fakeGui.calls.size() == drawn, "nothing is drawn once the scenario has ended");
        } else {
            Expect(false, "RunScenario(GuiRoundTrip.cs): " + error);
        }
    }

    const auto compileError = RunToEnd(*host, fixtures / "CompileError.cs");
    Expect(compileError == ScenarioState::CompileError, std::string("CompileError.cs: ") + br::scripting::ToString(compileError));
    Expect(br::scripting::ScriptHost::ExitCodeFor(compileError) == 2, "exit code for compile_error");

    const auto throws = RunToEnd(*host, fixtures / "Throws.cs");
    Expect(throws == ScenarioState::Failed, std::string("Throws.cs: ") + br::scripting::ToString(throws));
    Expect(br::scripting::ScriptHost::ExitCodeFor(throws) == 1, "exit code for failed");

    // A failure probe (D3D12 validation in the demo) fails a running scenario with its message.
    {
        if (host->RunScenario(fixtures / "Timeout.cs", {}, error, R"({"timeout_seconds": 0})")) {
            for (int frame = 0; frame < 2000 && host->State() != ScenarioState::Running; ++frame) {
                host->Tick(frame, 1.0 / 60);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            failNext = true;
            host->Tick(0, 1.0 / 60);
            Expect(host->State() == ScenarioState::Failed && host->ResultJson().find("probe failure") != std::string::npos,
                "a failure probe fails the scenario with its message");
        } else {
            Expect(false, "RunScenario(Timeout.cs): " + error);
        }
    }

    // Reload runs the last scenario again (after stopping it if it is still going).
    if (host->RunScenario(fixtures / "Timeout.cs", {}, error, R"({"timeout_seconds": 0})")) {
        for (int frame = 0; frame < 2000 && host->State() != ScenarioState::Running; ++frame) {
            host->Tick(frame, 1.0 / 60);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const int startsBefore = fake.starting;
        Expect(host->Reload(error), "Reload: " + error);
        Expect(fake.starting == startsBefore + 1 && br::scripting::IsBusy(host->State()), "a reload starts the scenario again");
        host->Stop("done");
        Expect(host->State() == ScenarioState::Failed && host->ResultJson().find("done") != std::string::npos, "Stop ends it with the reason");
    }

    const auto again = RunToEnd(*host, scenarios / "Hello.cs");
    Expect(again == ScenarioState::Passed, "Hello.cs a second time");
    Expect(!host->RunScenario(fixtures / "DoesNotExist.cs", {}, error), "a missing source was accepted");

    host.reset();
    if (g_failures != 0) {
        std::printf("--- host log ---\n%s", logs.c_str());
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("ScriptHostTests passed\n");
    return 0;
}
